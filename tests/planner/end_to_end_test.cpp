// tests/planner/end_to_end_test.cpp
//
// SQL text in, rows out, through the whole pipeline against a real database:
//
//   parse -> bind -> logical plan -> optimise -> physical plan -> execute
//
// `Session::sql()` is the single entry point. It reports which stage failed, so the tests
// can check that each kind of mistake is caught where it should be.
#include <gtest/gtest.h>

#include "execution/execution_context.h"
#include "execution/execution_engine.h"
#include "parser/parser.h"
#include "planner/catalog_reader.h"
#include "planner/logical_optimizer.h"
#include "planner/logical_planner.h"
#include "planner/physical_planner.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr storage::BufferPoolManager::Duration NO_FLUSHER{0};

enum class Stage { None, Parse, Bind, Physical, Execute };

struct QueryResult {
    Stage                                   failed_at = Stage::None;
    std::string                             error;
    std::string                             logical;   // plan as the logical planner built it
    std::string                             optimised; // after the optimiser
    std::vector<std::string>                columns;
    std::vector<std::vector<std::string>>   rows;
    bool                                    nothing_to_run = false;

    bool ok() const { return failed_at == Stage::None; }

    // "a,b;c,d": one row per ';'.
    std::string text() const {
        std::string out;
        for (const auto& row : rows) {
            out += out.empty() ? "" : ";";
            for (std::size_t i = 0; i < row.size(); ++i) {
                out += (i == 0 ? "" : ",") + row[i];
            }
        }
        return out;
    }

    // The rows in sorted order, for queries whose row order SQL does not define.
    std::string sortedText() const {
        std::vector<std::string> lines;
        for (const auto& row : rows) {
            std::string line;
            for (std::size_t i = 0; i < row.size(); ++i) {
                line += (i == 0 ? "" : ",") + row[i];
            }
            lines.push_back(std::move(line));
        }
        std::sort(lines.begin(), lines.end());
        std::string out;
        for (const auto& line : lines) {
            out += out.empty() ? "" : ";";
            out += line;
        }
        return out;
    }

    std::string header() const {
        std::string out;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            out += (i == 0 ? "" : ",") + columns[i];
        }
        return out;
    }
};

class Session {
public:
    Session() {
        dir_ = fs::temp_directory_path() / "dabbadb_end_to_end_tests";
        fs::remove_all(dir_);
        fs::create_directories(dir_);

        dm_ = std::make_unique<storage::DiskManager>();
        auto directory = storage::ArrayPageDirectory::open(*dm_, dir_);
        directory_ = directory.take();
        bpm_       = std::make_unique<storage::BufferPoolManager>(64, *dm_, *directory_, NO_FLUSHER);
        auto catalog = catalog::SystemCatalog::bootstrap(*bpm_, *directory_);
        catalog_ = std::make_unique<catalog::SystemCatalog>(catalog.take());
        reader_  = std::make_unique<planner::SystemCatalogReader>(*catalog_);
        ctx_     = std::make_unique<execution::ExecutionContext>(*bpm_, *catalog_);
    }

    ~Session() {
        ctx_.reset();
        reader_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        dm_.reset();
        fs::remove_all(dir_);
    }

    QueryResult sql(const std::string& text, bool optimise = true) {
        QueryResult result;

        auto parsed = parser::parse(text);
        if (parsed.isErr()) {
            return fail(std::move(result), Stage::Parse, parsed.error().toString());
        }
        auto bound = planner::planStatement(parsed.value(), *reader_);
        if (bound.isErr()) {
            return fail(std::move(result), Stage::Bind,
                        std::string(planner::planErrorKindName(bound.error().kind)) + " " +
                            bound.error().toString());
        }
        planner::LogicalPlanRef plan = bound.take();
        result.logical               = planner::toString(*plan);
        if (optimise) {
            plan = planner::optimizeLogical(std::move(plan));
        }
        result.optimised = planner::toString(*plan);

        auto physical = planner::planPhysical(*plan);
        if (physical.isErr()) {
            return fail(std::move(result), Stage::Physical, physical.error().message);
        }
        execution::AbstractPlanNode::Ref root = physical.take();
        if (root == nullptr) {
            result.nothing_to_run = true;
            return result;
        }
        for (const auto& column : root->outputSchema().columns()) {
            result.columns.push_back(column.name);
        }

        execution::ExecutionEngine engine(ctx_.get());
        auto                       rows = engine.execute(root.get());
        if (rows.isErr()) {
            return fail(std::move(result), Stage::Execute, rows.error().message);
        }
        for (const auto& row : rows.value()) {
            std::vector<std::string> cells;
            for (const auto& value : row.values()) {
                cells.push_back(planner::valueToString(value));
            }
            result.rows.push_back(std::move(cells));
        }
        return result;
    }

    // For statements that must succeed and return one affected-row count.
    std::string affected(const std::string& text) {
        QueryResult r = sql(text);
        return r.ok() ? r.text() : "FAILED: " + r.error;
    }

private:
    static QueryResult fail(QueryResult r, Stage stage, std::string message) {
        r.failed_at = stage;
        r.error     = std::move(message);
        return r;
    }

    fs::path                                      dir_;
    std::unique_ptr<storage::DiskManager>         dm_;
    std::unique_ptr<storage::PageDirectory>       directory_;
    std::unique_ptr<storage::BufferPoolManager>   bpm_;
    std::unique_ptr<catalog::SystemCatalog>       catalog_;
    std::unique_ptr<planner::SystemCatalogReader> reader_;
    std::unique_ptr<execution::ExecutionContext>  ctx_;
};

class EndToEndTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(db.affected("CREATE TABLE customers (id INT, name VARCHAR(20), city VARCHAR(20), "
                              "vip BOOL)"),
                  "0");
        ASSERT_EQ(db.affected("CREATE TABLE orders (id INT, customer_id INT, amount DOUBLE, "
                              "qty BIGINT)"),
                  "0");
        ASSERT_EQ(db.affected("CREATE TABLE cities (name VARCHAR(20), country VARCHAR(20))"), "0");

        ASSERT_EQ(db.affected("INSERT INTO customers VALUES "
                              "(1, 'Alice', 'Paris', TRUE), (2, 'Bob', 'Berlin', FALSE), "
                              "(3, 'Carol', 'Paris', FALSE), (4, 'Dave', 'Rome', TRUE)"),
                  "4");
        ASSERT_EQ(db.affected("INSERT INTO orders VALUES "
                              "(100, 1, 25.5, 2), (101, 1, 80.0, 1), (102, 2, 12.25, 5), "
                              "(103, 3, 99.99, 1), (104, 3, 5.0, 10), (105, 9, 40.0, 1)"),
                  "6");
        ASSERT_EQ(db.affected("INSERT INTO cities VALUES ('Paris', 'France'), "
                              "('Berlin', 'Germany'), ('Rome', 'Italy')"),
                  "3");
    }

    Session db;
};

} // namespace

// ─── Queries ─────────────────────────────────────────────────────────────────

TEST_F(EndToEndTest, SelectEverything) {
    auto r = db.sql("SELECT * FROM cities");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,country");
    EXPECT_EQ(r.text(), "'Paris','France';'Berlin','Germany';'Rome','Italy'");
}

TEST_F(EndToEndTest, ProjectionAndFilter) {
    auto r = db.sql("SELECT name, city FROM customers WHERE vip");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,city");
    EXPECT_EQ(r.text(), "'Alice','Paris';'Dave','Rome'");
}

TEST_F(EndToEndTest, ArithmeticAliasesAndMixedTypes) {
    auto r = db.sql("SELECT id, amount * qty AS total, -qty AS neg FROM orders WHERE id <= 102");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "id,total,neg");
    EXPECT_EQ(r.text(), "100,51.0,-2;101,80.0,-1;102,61.25,-5");
}

TEST_F(EndToEndTest, CompoundPredicates) {
    EXPECT_EQ(db.sql("SELECT id FROM orders WHERE amount > 20 AND qty = 1").text(), "101;103;105");
    EXPECT_EQ(db.sql("SELECT id FROM orders WHERE amount < 10 OR amount > 90").text(), "103;104");
    EXPECT_EQ(db.sql("SELECT id FROM orders WHERE NOT (customer_id = 1 OR customer_id = 3)").text(),
              "102;105");
    EXPECT_EQ(db.sql("SELECT name FROM customers WHERE city = 'Paris' AND NOT vip").text(),
              "'Carol'");
}

TEST_F(EndToEndTest, ConstantPredicates) {
    EXPECT_EQ(db.sql("SELECT id FROM cities WHERE 1 = 2").text(), "");
    EXPECT_EQ(db.sql("SELECT name FROM cities WHERE 1 = 1").rows.size(), 3u);
}

// ─── Joins ───────────────────────────────────────────────────────────────────

TEST_F(EndToEndTest, InnerJoin) {
    auto r = db.sql("SELECT customers.name, orders.amount FROM customers "
                    "JOIN orders ON customers.id = orders.customer_id "
                    "WHERE orders.amount > 20");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,amount");
    EXPECT_EQ(r.text(), "'Alice',25.5;'Alice',80.0;'Carol',99.99");
}

TEST_F(EndToEndTest, ImplicitJoinBecomesAnInnerJoin) {
    auto r = db.sql("SELECT c.name, o.id AS order_id FROM customers c, orders o "
                    "WHERE c.id = o.customer_id AND c.city = 'Paris' AND o.qty = 1");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,order_id");
    EXPECT_EQ(r.text(), "'Alice',101;'Carol',103");
    // The optimiser turned the cross join into an inner join and split the filter.
    EXPECT_NE(r.logical.find("(filter"), std::string::npos);
    EXPECT_NE(r.optimised.find("(join (= c.id o.customer_id)"), std::string::npos) << r.optimised;
    EXPECT_NE(r.optimised.find("(filter (= c.city 'Paris') (scan customers c))"),
              std::string::npos)
        << r.optimised;
    EXPECT_NE(r.optimised.find("(filter (= o.qty 1) (scan orders o))"), std::string::npos)
        << r.optimised;
}

TEST_F(EndToEndTest, JoinOnTablesSharingAColumnName) {
    auto r = db.sql("SELECT customers.id, orders.id AS order_id FROM customers "
                    "JOIN orders ON customers.id = orders.customer_id WHERE customers.vip");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "id,order_id");
    EXPECT_EQ(r.text(), "1,100;1,101");
}

TEST_F(EndToEndTest, JoinOnTablesSharingTheNameColumn) {
    auto r = db.sql("SELECT customers.name, cities.country FROM customers "
                    "JOIN cities ON customers.city = cities.name");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.sortedText(), "'Alice','France';'Bob','Germany';'Carol','France';'Dave','Italy'");
}

TEST_F(EndToEndTest, ThreeWayJoin) {
    auto r = db.sql("SELECT customers.name, orders.id AS order_id, cities.country "
                    "FROM customers, orders, cities "
                    "WHERE customers.id = orders.customer_id AND customers.city = cities.name "
                    "AND orders.amount >= 25.5");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "'Alice',100,'France';'Alice',101,'France';'Carol',103,'France'");
}

TEST_F(EndToEndTest, SelfJoin) {
    auto r = db.sql("SELECT a.name, b.name AS other FROM customers a, customers b "
                    "WHERE a.city = b.city AND a.id < b.id");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,other");
    EXPECT_EQ(r.text(), "'Alice','Carol'");
}

TEST_F(EndToEndTest, CrossJoinCount) {
    auto r = db.sql("SELECT customers.id FROM customers CROSS JOIN cities");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.rows.size(), 12u);
}

TEST_F(EndToEndTest, OptimisedAndLiteralPlansReturnTheSameRows) {
    const char* queries[] = {
        "SELECT name FROM customers WHERE vip AND city = 'Paris'",
        "SELECT c.name, o.amount FROM customers c, orders o WHERE c.id = o.customer_id",
        "SELECT c.name FROM customers c JOIN orders o ON c.id = o.customer_id AND o.amount > 30",
        "SELECT a.id, b.id AS bid FROM orders a, orders b WHERE a.qty < b.qty AND a.amount > 20",
        "SELECT c.name, ci.country FROM customers c, cities ci, orders o "
        "WHERE c.city = ci.name AND c.id = o.customer_id AND NOT c.vip",
        "SELECT 1 AS one FROM customers, cities",
        "SELECT c.id FROM customers c, orders o WHERE c.vip OR o.amount > 90",
    };
    for (const char* query : queries) {
        auto literal   = db.sql(query, /*optimise=*/false);
        auto optimised = db.sql(query, /*optimise=*/true);
        ASSERT_TRUE(literal.ok()) << query << ": " << literal.error;
        ASSERT_TRUE(optimised.ok()) << query << ": " << optimised.error;
        EXPECT_EQ(optimised.header(), literal.header()) << query;
        EXPECT_EQ(optimised.text(), literal.text()) << query;
    }
}

// ─── Data changes ────────────────────────────────────────────────────────────

TEST_F(EndToEndTest, UpdateThenSelect) {
    EXPECT_EQ(db.affected("UPDATE orders SET amount = amount * 2, qty = qty + 1 "
                          "WHERE customer_id = 3"),
              "2");
    EXPECT_EQ(db.sql("SELECT id, amount, qty FROM orders WHERE customer_id = 3").text(),
              "103,199.98,2;104,10.0,11");
    EXPECT_EQ(db.affected("UPDATE customers SET vip = NOT vip"), "4");
    EXPECT_EQ(db.sql("SELECT name FROM customers WHERE vip").text(), "'Bob';'Carol'");
}

TEST_F(EndToEndTest, DeleteThenSelect) {
    EXPECT_EQ(db.affected("DELETE FROM orders WHERE amount < 30"), "3");
    EXPECT_EQ(db.sql("SELECT id FROM orders").text(), "101;103;105");
    EXPECT_EQ(db.affected("DELETE FROM orders"), "3");
    EXPECT_EQ(db.sql("SELECT id FROM orders").rows.size(), 0u);
}

TEST_F(EndToEndTest, CreateInsertAndQueryANewTable) {
    EXPECT_EQ(db.affected("CREATE TABLE tags (label CHAR(4), weight INT)"), "0");
    EXPECT_EQ(db.affected("INSERT INTO tags VALUES ('ab', 3), ('cd', 1 + 1), ('ef', -7)"), "3");
    auto r = db.sql("SELECT label, weight * 10 FROM tags WHERE weight > 0");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "label,expr2");
    EXPECT_EQ(r.rows.size(), 2u);
    EXPECT_EQ(r.rows[0][1], "30");
    EXPECT_EQ(r.rows[1][1], "20");
}

TEST_F(EndToEndTest, IfNotExistsAndIfExistsDoNothing) {
    auto r = db.sql("CREATE TABLE IF NOT EXISTS cities (x INT)");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_TRUE(r.nothing_to_run);
    EXPECT_EQ(db.sql("SELECT * FROM cities").rows.size(), 3u);

    r = db.sql("DROP TABLE IF EXISTS no_such_table");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_TRUE(r.nothing_to_run);
}

// ─── Errors are caught at the right stage ────────────────────────────────────

TEST_F(EndToEndTest, ParseErrors) {
    EXPECT_EQ(db.sql("SELEC id FROM orders").failed_at, Stage::Parse);
    EXPECT_EQ(db.sql("SELECT id FROM").failed_at, Stage::Parse);
}

TEST_F(EndToEndTest, BindErrors) {
    auto r = db.sql("SELECT nope FROM orders");
    EXPECT_EQ(r.failed_at, Stage::Bind);
    EXPECT_NE(r.error.find("ColumnNotFound"), std::string::npos) << r.error;

    r = db.sql("SELECT id FROM nowhere");
    EXPECT_EQ(r.failed_at, Stage::Bind);
    EXPECT_NE(r.error.find("TableNotFound"), std::string::npos) << r.error;

    r = db.sql("SELECT id FROM customers, orders");
    EXPECT_EQ(r.failed_at, Stage::Bind);
    EXPECT_NE(r.error.find("AmbiguousColumn"), std::string::npos) << r.error;

    r = db.sql("SELECT id FROM orders WHERE amount = 'text'");
    EXPECT_EQ(r.failed_at, Stage::Bind);
    EXPECT_NE(r.error.find("TypeMismatch"), std::string::npos) << r.error;

    r = db.sql("CREATE TABLE cities (x INT)");
    EXPECT_EQ(r.failed_at, Stage::Bind);
    EXPECT_NE(r.error.find("TableExists"), std::string::npos) << r.error;

    r = db.sql("INSERT INTO cities VALUES ('only one')");
    EXPECT_EQ(r.failed_at, Stage::Bind);
}

TEST_F(EndToEndTest, UnsupportedOperationsFailInThePhysicalPlanner) {
    auto r = db.sql("SELECT DISTINCT city FROM customers");
    EXPECT_EQ(r.failed_at, Stage::Physical);
    EXPECT_NE(r.error.find("DISTINCT"), std::string::npos) << r.error;

    r = db.sql("DROP TABLE cities");
    EXPECT_EQ(r.failed_at, Stage::Physical);
    EXPECT_EQ(db.sql("SELECT * FROM cities").rows.size(), 3u) << "the table must still be there";

    r = db.sql("SELECT id, id FROM orders");
    EXPECT_EQ(r.failed_at, Stage::Physical);
}

TEST_F(EndToEndTest, FailedStatementsChangeNothing) {
    db.sql("UPDATE orders SET amount = 0 WHERE nope = 1");
    db.sql("DELETE FROM orders WHERE amount = 'x'");
    EXPECT_EQ(db.sql("SELECT id FROM orders").rows.size(), 6u);
    EXPECT_EQ(db.sql("SELECT amount FROM orders WHERE id = 100").text(), "25.5");
}

// ─── GROUP BY and aggregates ─────────────────────────────────────────────────

TEST_F(EndToEndTest, GroupByCountPerCustomer) {
    auto r = db.sql("SELECT customer_id, COUNT(*) AS n FROM orders GROUP BY customer_id");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "customer_id,n");
    EXPECT_EQ(r.text(), "1,2;2,1;3,2;9,1");
}

TEST_F(EndToEndTest, EveryAggregate) {
    auto r = db.sql("SELECT customer_id, COUNT(*), COUNT(amount), SUM(qty), MIN(amount), MAX(id), "
                    "AVG(amount), SUM(amount) FROM orders GROUP BY customer_id");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "customer_id,expr2,expr3,expr4,expr5,expr6,expr7,expr8");
    EXPECT_EQ(r.text(),
              "1,2,2,3,25.5,101,52.75,105.5;"
              "2,1,1,5,12.25,102,12.25,12.25;"
              "3,2,2,11,5.0,104,52.495,104.99;"
              "9,1,1,1,40.0,105,40.0,40.0");
}

TEST_F(EndToEndTest, GroupByStringKey) {
    auto r = db.sql("SELECT city, COUNT(*) AS n, MIN(name) AS first FROM customers GROUP BY city");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "'Berlin',1,'Bob';'Paris',2,'Alice';'Rome',1,'Dave'");
}

TEST_F(EndToEndTest, WhereRunsBeforeTheGrouping) {
    auto r = db.sql("SELECT customer_id, SUM(amount) AS total FROM orders WHERE amount > 20 "
                    "GROUP BY customer_id");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "1,105.5;3,99.99;9,40.0");
}

TEST_F(EndToEndTest, HavingFiltersGroups) {
    auto r = db.sql("SELECT customer_id, COUNT(*) AS n FROM orders GROUP BY customer_id "
                    "HAVING COUNT(*) > 1");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "1,2;3,2");

    // HAVING may use an aggregate that is not selected, and a key.
    r = db.sql("SELECT customer_id FROM orders GROUP BY customer_id "
               "HAVING SUM(amount) > 50 AND customer_id < 9");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "1;3");
}

TEST_F(EndToEndTest, ExpressionsOverKeysAndAggregates) {
    auto r = db.sql("SELECT customer_id * 10 AS k, SUM(amount) / COUNT(*) AS mean, "
                    "MAX(qty) - MIN(qty) AS spread FROM orders GROUP BY customer_id * 10");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "k,mean,spread");
    EXPECT_EQ(r.text(), "10,52.75,1;20,12.25,0;30,52.495,9;90,40.0,0");
}

TEST_F(EndToEndTest, SeveralKeys) {
    auto r = db.sql("SELECT city, vip, COUNT(*) AS n FROM customers GROUP BY city, vip");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "'Berlin',false,1;'Paris',false,1;'Paris',true,1;'Rome',true,1");
}

TEST_F(EndToEndTest, GroupByWithoutAggregatesIsDistinct) {
    auto r = db.sql("SELECT city FROM customers GROUP BY city");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "'Berlin';'Paris';'Rome'");
}

TEST_F(EndToEndTest, GroupByOverAJoin) {
    auto r = db.sql("SELECT c.name, SUM(o.amount) AS total, COUNT(*) AS n FROM customers c "
                    "JOIN orders o ON c.id = o.customer_id GROUP BY c.name");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "'Alice',105.5,2;'Bob',12.25,1;'Carol',104.99,2");
}

TEST_F(EndToEndTest, GroupByOverAJoinOnKeysWithTheSameName) {
    auto r = db.sql("SELECT c.id, o.id AS oid, COUNT(*) AS n FROM customers c, orders o "
                    "WHERE c.id = o.customer_id AND o.id < 102 GROUP BY c.id, o.id");
    ASSERT_TRUE(r.ok()) << r.error << " " << r.optimised;
    EXPECT_EQ(r.header(), "id,oid,n") << r.optimised;
    EXPECT_EQ(r.text(), "1,100,1;1,101,1");
}

TEST_F(EndToEndTest, AggregatesWithoutGroupBy) {
    auto r = db.sql("SELECT COUNT(*) AS n, SUM(qty) AS q, MAX(amount) AS top, AVG(qty) AS mean "
                    "FROM orders");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "6,20,99.99,3.3333333333333335");

    EXPECT_EQ(db.sql("SELECT COUNT(*) FROM orders WHERE amount > 1000").text(), "0");
    EXPECT_EQ(db.sql("SELECT COUNT(*) + 1 AS n FROM orders").text(), "7");
}

TEST_F(EndToEndTest, AggregatesWithoutGroupByOverNothing) {
    auto r = db.sql("SELECT SUM(qty) FROM orders WHERE amount > 1000");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.failed_at, Stage::Execute);

    // Keyed grouping over nothing is just no groups.
    r = db.sql("SELECT customer_id, SUM(qty) FROM orders WHERE amount > 1000 GROUP BY customer_id");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.text(), "");
}

TEST_F(EndToEndTest, ForcesTheSortToSpill) {
    // 1000 rows, 7 groups: the default run size is 1024, so insert more than that.
    ASSERT_EQ(db.affected("CREATE TABLE big (id INT, g INT)"), "0");
    std::string values;
    for (int i = 0; i < 2500; ++i) {
        values += (i == 0 ? "" : ", ") + std::string("(") + std::to_string(i) + ", " + std::to_string(i % 7) + ")";
    }
    ASSERT_EQ(db.affected("INSERT INTO big VALUES " + values), "2500");
    auto r = db.sql("SELECT g, COUNT(*) AS n, SUM(id) AS s FROM big GROUP BY g");
    ASSERT_TRUE(r.ok()) << r.error;
    ASSERT_EQ(r.rows.size(), 7u);
    EXPECT_EQ(r.rows[0][0], "0");
    EXPECT_EQ(r.rows[0][1], "358"); // ids 0, 7, ..., 2499
    EXPECT_EQ(r.rows[6][0], "6");
}

TEST_F(EndToEndTest, OptimisedAndLiteralGroupedPlansAgree) {
    const char* queries[] = {
        "SELECT customer_id, COUNT(*) FROM orders WHERE amount > 20 GROUP BY customer_id",
        "SELECT c.city, SUM(o.amount) FROM customers c, orders o WHERE c.id = o.customer_id "
        "AND o.qty = 1 GROUP BY c.city",
        "SELECT customer_id FROM orders GROUP BY customer_id HAVING MAX(amount) > 50",
        "SELECT COUNT(*), MIN(id) FROM orders WHERE qty > 1",
    };
    for (const char* query : queries) {
        auto literal   = db.sql(query, /*optimise=*/false);
        auto optimised = db.sql(query, /*optimise=*/true);
        ASSERT_TRUE(literal.ok()) << query << ": " << literal.error;
        ASSERT_TRUE(optimised.ok()) << query << ": " << optimised.error;
        EXPECT_EQ(literal.text(), optimised.text()) << query;
    }
}

TEST_F(EndToEndTest, GroupedPlanShapeAfterOptimising) {
    auto r = db.sql("SELECT customer_id, COUNT(*) AS n FROM orders WHERE amount > 20 "
                    "GROUP BY customer_id HAVING COUNT(*) > 1");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.logical,
              "(project (orders.customer_id (as agg0 n)) (filter (> agg0 1) (aggregate "
              "(keys orders.customer_id) (aggs (count *)) (filter (> orders.amount 20) "
              "(scan orders)))))");
}

TEST_F(EndToEndTest, GroupByErrors) {
    auto bind = [&](const char* sql) {
        auto r = db.sql(sql);
        EXPECT_EQ(r.failed_at, Stage::Bind) << sql;
        return r.error;
    };
    EXPECT_NE(bind("SELECT id, COUNT(*) FROM orders GROUP BY customer_id")
                  .find("'id' must appear in the GROUP BY"), std::string::npos);
    EXPECT_NE(bind("SELECT id, COUNT(*) FROM orders").find("must appear in the GROUP BY"),
              std::string::npos);
    EXPECT_NE(bind("SELECT customer_id FROM orders WHERE COUNT(*) > 1 GROUP BY customer_id")
                  .find("not allowed here"), std::string::npos);
    EXPECT_NE(bind("SELECT customer_id FROM orders GROUP BY COUNT(*)").find("not allowed here"),
              std::string::npos);
    EXPECT_NE(bind("SELECT SUM(COUNT(*)) FROM orders").find("not allowed here"), std::string::npos);
    EXPECT_NE(bind("SELECT SUM(name) FROM customers").find("SUM needs a numeric argument"),
              std::string::npos);
    EXPECT_NE(bind("SELECT AVG(city) FROM customers").find("AVG needs a numeric argument"),
              std::string::npos);
    EXPECT_NE(bind("SELECT SUM(*) FROM orders").find("only allowed as the argument of COUNT"),
              std::string::npos);
    EXPECT_NE(bind("SELECT FOO(id) FROM orders").find("unknown function 'FOO'"), std::string::npos);
    EXPECT_NE(bind("SELECT customer_id FROM orders GROUP BY customer_id HAVING amount > 1")
                  .find("must appear in the GROUP BY"), std::string::npos);
    EXPECT_NE(bind("SELECT customer_id FROM orders GROUP BY customer_id HAVING COUNT(*)")
                  .find("HAVING must be a BOOLEAN"), std::string::npos);
    EXPECT_NE(bind("SELECT * FROM orders GROUP BY id").find("must appear in the GROUP BY"),
              std::string::npos);
    EXPECT_NE(bind("SELECT nope FROM orders GROUP BY nope").find("no column named 'nope'"),
              std::string::npos);
    EXPECT_NE(bind("UPDATE orders SET qty = COUNT(*)").size(), 0u);
}

TEST_F(EndToEndTest, StarOverAGroupedQueryWorksWhenEveryColumnIsAKey) {
    auto r = db.sql("SELECT * FROM cities GROUP BY name, country");
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.header(), "name,country");
    EXPECT_EQ(r.rows.size(), 3u);
}
