// tests/planner/physical_planner_test.cpp
//
// Two kinds of test. The shape tests plan against the in-memory FakeCatalog and check the
// node types and output schemas of the physical plan (the physical planner never touches
// the catalog, so no disk is needed). The end-to-end tests run SQL against a real database
// through ExecutionEngine, and check that the optimised plan returns exactly the rows the
// unoptimised one does.
#include <gtest/gtest.h>

#include "execution/execution_context.h"
#include "execution/execution_engine.h"
#include "execution/plans/nested_loop_join_plan_node.h"
#include "execution/plans/sort_plan_node.h"
#include "planner/logical_optimizer.h"
#include "planner/physical_planner.h"
#include "planner_test_util.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <filesystem>
#include <memory>

using namespace planner_test;
namespace fs = std::filesystem;
using execution::AbstractPlanNode;
using execution::PlanNodeType;

namespace {

const char* typeName(PlanNodeType type) {
    switch (type) {
        case PlanNodeType::SeqScan:        return "scan";
        case PlanNodeType::Filter:         return "filter";
        case PlanNodeType::Project:        return "project";
        case PlanNodeType::Insert:         return "insert";
        case PlanNodeType::Update:         return "update";
        case PlanNodeType::Delete:         return "delete";
        case PlanNodeType::NestedLoopJoin: return "nlj";
        case PlanNodeType::CreateTable:    return "create-table";
        case PlanNodeType::Sort:           return "sort";
    }
    return "?";
}

// "(project[id,name] (scan[id,name,...]))": node type with its output column names.
std::string dump(const AbstractPlanNode& node) {
    std::string out = std::string("(") + typeName(node.type()) + "[";
    const auto& columns = node.outputSchema().columns();
    for (std::size_t i = 0; i < columns.size(); ++i) {
        out += (i == 0 ? "" : ",") + columns[i].name;
    }
    out += "]";
    for (std::size_t i = 0; i < node.childCount(); ++i) {
        out += " " + dump(*node.childAt(i));
    }
    return out + ")";
}

// Plans `sql` all the way down against the FakeCatalog.
std::string physical(const std::string& sql, bool optimize = true) {
    FakeCatalog catalog;
    auto        logical = planOrNull(sql, catalog);
    if (logical == nullptr) {
        return "LOGICAL PLAN FAILED";
    }
    if (optimize) {
        logical = planner::optimizeLogical(std::move(logical));
    }
    auto result = planner::planPhysical(*logical);
    if (result.isErr()) {
        return "ERROR " + result.error().message;
    }
    AbstractPlanNode::Ref plan = result.take();
    return plan == nullptr ? "NULL" : dump(*plan);
}

} // namespace

// ─── Shape ───────────────────────────────────────────────────────────────────

TEST(PhysicalPlannerTest, ScanFilterProject) {
    EXPECT_EQ(physical("SELECT name FROM users WHERE id > 1"),
              "(project[name] (filter[id,name,balance,active] (scan[id,name,balance,active])))");
}

TEST(PhysicalPlannerTest, JoinIsANestedLoopOverTheNarrowedInputs) {
    EXPECT_EQ(physical("SELECT users.name FROM users, orders WHERE users.id = orders.user_id"),
              "(project[name] (nlj[id,name,user_id] (project[id,name] "
              "(scan[id,name,balance,active])) (project[user_id] (scan[oid,user_id,total]))))");
}

TEST(PhysicalPlannerTest, CrossJoinHasNoPredicate) {
    FakeCatalog catalog;
    auto        logical = planOrNull("SELECT users.id FROM users CROSS JOIN orders", catalog);
    ASSERT_NE(logical, nullptr);
    auto result = planner::planPhysical(*logical);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    const auto* join = result.value()->childAt(0);
    ASSERT_EQ(join->type(), PlanNodeType::NestedLoopJoin);
    EXPECT_EQ(static_cast<const execution::NestedLoopJoinPlanNode*>(join)->predicate(), nullptr);
}

TEST(PhysicalPlannerTest, ClashingRightColumnsAreRenamedUnderAProject) {
    EXPECT_EQ(physical("SELECT users.id, profiles.id AS pid FROM users JOIN profiles "
                       "ON users.id = profiles.id",
                       /*optimize=*/false),
              "(project[id,pid] (nlj[id,name,balance,active,profiles.id,bio] "
              "(scan[id,name,balance,active]) (project[profiles.id,bio] (scan[id,bio]))))");
}

TEST(PhysicalPlannerTest, SelfJoinRenamesTheSecondCopy) {
    EXPECT_EQ(physical("SELECT a.id, b.id AS bid FROM users a, users b WHERE a.id = b.id",
                       /*optimize=*/false),
              "(project[id,bid] (filter[id,name,balance,active,b.id,b.name,b.balance,b.active] "
              "(nlj[id,name,balance,active,b.id,b.name,b.balance,b.active] "
              "(scan[id,name,balance,active]) "
              "(project[b.id,b.name,b.balance,b.active] (scan[id,name,balance,active])))))");
}

TEST(PhysicalPlannerTest, InsertUpdateDelete) {
    EXPECT_EQ(physical("INSERT INTO profiles VALUES (1, 'x')"), "(insert[affected_rows])");
    EXPECT_EQ(physical("UPDATE users SET balance = balance + 1 WHERE id = 1"),
              "(update[affected_rows] (filter[id,name,balance,active] "
              "(scan[id,name,balance,active])))");
    EXPECT_EQ(physical("DELETE FROM users"),
              "(delete[affected_rows] (scan[id,name,balance,active]))");
}

TEST(PhysicalPlannerTest, CreateTable) {
    EXPECT_EQ(physical("CREATE TABLE fresh (id INT, label VARCHAR(8))"),
              "(create-table[affected_rows])");
}

TEST(PhysicalPlannerTest, UnaryMinusAndNotTranslate) {
    EXPECT_EQ(physical("SELECT -id, NOT active FROM users"),
              "(project[expr1,expr2] (scan[id,name,balance,active]))");
}

TEST(PhysicalPlannerTest, SortKeepsTheChildSchemaAndTranslatesItsKeys) {
    FakeCatalog catalog;
    auto        select = planOrNull("SELECT id FROM users", catalog);
    auto        scan   = std::move(select->releaseChildren()[0]);

    std::vector<planner::LogicalSortKey> keys;
    const planner::LogicalColumn&        name = scan->output()[1];
    keys.push_back(planner::LogicalSortKey{
        std::make_unique<planner::LogicalColumnRef>(*name.source, name.qualifier, name.name,
                                                    name.type, name.length),
        false});
    planner::LogicalSort sort(std::move(scan), std::move(keys));

    auto result = planner::planPhysical(sort);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(dump(*result.value()), "(sort[id,name,balance,active] (scan[id,name,balance,active]))");
    const auto* node = static_cast<const execution::SortPlanNode*>(result.value().get());
    ASSERT_EQ(node->keys().size(), 1u);
    EXPECT_FALSE(node->keys()[0].ascending);
}

// ─── Statements with nothing to run, or no operator yet ──────────────────────

TEST(PhysicalPlannerTest, DistinctIsNotSupportedYet) {
    EXPECT_EQ(physical("SELECT DISTINCT id FROM users").substr(0, 36),
              "ERROR SELECT DISTINCT is not support");
}

TEST(PhysicalPlannerTest, DropOfAnExistingTableIsNotSupportedYet) {
    EXPECT_EQ(physical("DROP TABLE users").substr(0, 29), "ERROR DROP TABLE is not suppo");
}

TEST(PhysicalPlannerTest, DropIfExistsOfAMissingTableIsNull) {
    EXPECT_EQ(physical("DROP TABLE IF EXISTS nowhere"), "NULL");
}

TEST(PhysicalPlannerTest, CreateIfNotExistsOfAnExistingTableIsNull) {
    EXPECT_EQ(physical("CREATE TABLE IF NOT EXISTS users (id INT)"), "NULL");
}

TEST(PhysicalPlannerTest, DuplicateOutputNamesAreRejectedByTheProject) {
    EXPECT_EQ(physical("SELECT id, id FROM users").substr(0, 5), "ERROR");
}

// ─── End to end ──────────────────────────────────────────────────────────────

namespace {
constexpr storage::BufferPoolManager::Duration NO_FLUSHER{0};
}

class PhysicalPlannerE2ETest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_physical_planner_tests";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);

        dm_ = std::make_unique<storage::DiskManager>();
        auto directory = storage::ArrayPageDirectory::open(*dm_, test_dir_);
        ASSERT_TRUE(directory.isOk()) << directory.error().message;
        directory_ = directory.take();
        bpm_       = std::make_unique<storage::BufferPoolManager>(32, *dm_, *directory_, NO_FLUSHER);

        auto catalog = catalog::SystemCatalog::bootstrap(*bpm_, *directory_);
        ASSERT_TRUE(catalog.isOk()) << catalog.error().message;
        catalog_ = std::make_unique<catalog::SystemCatalog>(catalog.take());
        reader_  = std::make_unique<planner::SystemCatalogReader>(*catalog_);
        ctx_     = std::make_unique<execution::ExecutionContext>(*bpm_, *catalog_);

        ASSERT_EQ(run("CREATE TABLE users (id INT, name VARCHAR(16), active BOOL)"), "0");
        ASSERT_EQ(run("CREATE TABLE orders (oid INT, user_id INT, total DOUBLE)"), "0");
        ASSERT_EQ(run("CREATE TABLE profiles (id INT, bio VARCHAR(16))"), "0");
        ASSERT_EQ(run("INSERT INTO users VALUES (1, 'ann', TRUE), (2, 'bo', FALSE), "
                      "(3, 'cy', TRUE), (4, 'di', TRUE)"),
                  "4");
        ASSERT_EQ(run("INSERT INTO orders VALUES (10, 1, 5.0), (11, 1, 50.0), (12, 2, 75.5), "
                      "(13, 3, 20.0), (14, 9, 99.0)"),
                  "5");
        ASSERT_EQ(run("INSERT INTO profiles VALUES (1, 'one'), (3, 'three')"), "2");
    }

    void TearDown() override {
        ctx_.reset();
        reader_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        dm_.reset();
        fs::remove_all(test_dir_);
    }

    // Runs `sql` and renders the rows as "a,b;c,d". Errors render as "ERROR ...", a
    // statement with nothing to run as "NOTHING".
    std::string run(const std::string& sql, bool optimize = true) {
        auto parsed = parser::parse(sql);
        if (parsed.isErr()) {
            return "PARSE ERROR " + parsed.error().toString();
        }
        auto logical = planner::planStatement(parsed.value(), *reader_);
        if (logical.isErr()) {
            return "PLAN ERROR " + logical.error().toString();
        }
        planner::LogicalPlanRef plan = logical.take();
        if (optimize) {
            plan = planner::optimizeLogical(std::move(plan));
        }
        auto physical_plan = planner::planPhysical(*plan);
        if (physical_plan.isErr()) {
            return "ERROR " + physical_plan.error().message;
        }
        AbstractPlanNode::Ref root = physical_plan.take();
        if (root == nullptr) {
            return "NOTHING";
        }
        execution::ExecutionEngine engine(ctx_.get());
        auto                       rows = engine.execute(root.get());
        if (rows.isErr()) {
            return "EXEC ERROR " + rows.error().message;
        }
        std::string out;
        for (const auto& row : rows.value()) {
            out += out.empty() ? "" : ";";
            for (std::size_t i = 0; i < row.values().size(); ++i) {
                out += (i == 0 ? "" : ",") + planner::valueToString(row.get(i));
            }
        }
        return out;
    }

    // The optimised and unoptimised plans must agree.
    void expectSameRows(const std::string& sql) {
        const std::string plain     = run(sql, /*optimize=*/false);
        const std::string optimised = run(sql, /*optimize=*/true);
        EXPECT_EQ(optimised, plain) << sql;
        EXPECT_EQ(plain.find("ERROR"), std::string::npos) << sql << ": " << plain;
    }

    fs::path                                      test_dir_;
    std::unique_ptr<storage::DiskManager>         dm_;
    std::unique_ptr<storage::PageDirectory>       directory_;
    std::unique_ptr<storage::BufferPoolManager>   bpm_;
    std::unique_ptr<catalog::SystemCatalog>       catalog_;
    std::unique_ptr<planner::SystemCatalogReader> reader_;
    std::unique_ptr<execution::ExecutionContext>  ctx_;
};

TEST_F(PhysicalPlannerE2ETest, SelectWithFilter) {
    EXPECT_EQ(run("SELECT name FROM users WHERE id > 2"), "'cy';'di'");
    EXPECT_EQ(run("SELECT id, name FROM users WHERE active AND id < 4"), "1,'ann';3,'cy'");
}

TEST_F(PhysicalPlannerE2ETest, ComputedAndNegatedItems) {
    EXPECT_EQ(run("SELECT id * 10, -id FROM users WHERE id <= 2"), "10,-1;20,-2");
    EXPECT_EQ(run("SELECT NOT active FROM users WHERE id = 2"), "true");
}

TEST_F(PhysicalPlannerE2ETest, JoinWithDistinctColumnNames) {
    EXPECT_EQ(run("SELECT users.name, orders.total FROM users JOIN orders "
                  "ON users.id = orders.user_id WHERE orders.total > 10"),
              "'ann',50.0;'bo',75.5;'cy',20.0");
}

TEST_F(PhysicalPlannerE2ETest, JoinWithAClashingColumnName) {
    EXPECT_EQ(run("SELECT users.name, profiles.bio FROM users, profiles "
                  "WHERE users.id = profiles.id"),
              "'ann','one';'cy','three'");
    EXPECT_EQ(run("SELECT profiles.id FROM users JOIN profiles ON users.id = profiles.id"),
              "1;3");
}

TEST_F(PhysicalPlannerE2ETest, SelfJoin) {
    EXPECT_EQ(run("SELECT a.id, b.id AS other FROM users a, users b "
                  "WHERE a.id + 1 = b.id AND a.active"),
              "1,2;3,4");
}

TEST_F(PhysicalPlannerE2ETest, ThreeWayJoin) {
    EXPECT_EQ(run("SELECT users.name, orders.oid, profiles.bio FROM users, orders, profiles "
                  "WHERE users.id = orders.user_id AND users.id = profiles.id "
                  "AND orders.total < 30"),
              "'ann',10,'one';'cy',13,'three'");
}

TEST_F(PhysicalPlannerE2ETest, OptimisedAndUnoptimisedPlansAgree) {
    expectSameRows("SELECT name FROM users WHERE id > 1 AND active");
    expectSameRows("SELECT users.name, orders.total FROM users, orders "
                   "WHERE users.id = orders.user_id AND orders.total > 10 AND users.active");
    expectSameRows("SELECT users.name FROM users JOIN orders ON users.id = orders.user_id");
    expectSameRows("SELECT a.id, b.id AS bid FROM users a, users b WHERE a.id < b.id");
    expectSameRows("SELECT users.id FROM users, orders, profiles "
                   "WHERE users.id = orders.user_id AND users.id = profiles.id");
    expectSameRows("SELECT 1 AS one FROM users, orders");
    expectSameRows("SELECT users.id FROM users, orders "
                   "WHERE users.active OR orders.total > 90");
}

TEST_F(PhysicalPlannerE2ETest, UpdateAndDelete) {
    EXPECT_EQ(run("UPDATE orders SET total = total * 2 WHERE user_id = 1"), "2");
    EXPECT_EQ(run("SELECT total FROM orders WHERE user_id = 1"), "10.0;100.0");
    EXPECT_EQ(run("DELETE FROM orders WHERE total > 90"), "2");
    EXPECT_EQ(run("SELECT oid FROM orders"), "10;12;13");
}

TEST_F(PhysicalPlannerE2ETest, CreateIfNotExistsOfAnExistingTableDoesNothing) {
    EXPECT_EQ(run("CREATE TABLE IF NOT EXISTS users (id INT)"), "NOTHING");
    EXPECT_EQ(run("SELECT id FROM users WHERE id = 1"), "1");
}

TEST_F(PhysicalPlannerE2ETest, DistinctIsReportedNotSilentlyDropped) {
    EXPECT_NE(run("SELECT DISTINCT active FROM users").find("not supported"), std::string::npos);
}
