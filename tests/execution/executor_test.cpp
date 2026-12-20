// tests/execution/executor_test.cpp
#include <gtest/gtest.h>
#include "access_method/heap/table_heap.h"
#include "access_method/schema/column.h"
#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "execution/execution_context.h"
#include "execution/execution_engine.h"
#include "execution/executor_factory.h"
#include "execution/expressions/arithmetic_expression.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/expressions/logic_expression.h"
#include "execution/plans/create_table_plan_node.h"
#include "execution/plans/delete_plan_node.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/insert_plan_node.h"
#include "execution/plans/nested_loop_join_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "execution/plans/update_plan_node.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <variant>
#include <vector>

using namespace storage;
using namespace access_method;
using namespace catalog;
using namespace execution;
namespace fs = std::filesystem;

namespace {
constexpr BufferPoolManager::Duration NO_FLUSHER{0};

// A pipeline that never terminates would hang ctest forever. Every drain is
// capped, and hitting the cap is itself a failure -- which is what turns the
// Halloween-problem tests from "CI hangs" into "test fails in milliseconds".
constexpr std::size_t MAX_TUPLES_DRAINED = 1000;
} // namespace

// ─── Fixture ─────────────────────────────────────────────────────────────────

class ExecutorTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_execution_tests";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);

        dm_ = std::make_unique<DiskManager>();
        auto directory_result = ArrayPageDirectory::open(*dm_, test_dir_);
        ASSERT_TRUE(directory_result.isOk()) << directory_result.error().message;
        directory_ = directory_result.take();
        bpm_       = std::make_unique<BufferPoolManager>(16, *dm_, *directory_, NO_FLUSHER);

        // bootstrap() requires pageCount() == 0, so it has to be the very first
        // thing done to a fresh directory.
        auto catalog_result = SystemCatalog::bootstrap(*bpm_, *directory_);
        ASSERT_TRUE(catalog_result.isOk()) << catalog_result.error().message;
        catalog_ = std::make_unique<SystemCatalog>(catalog_result.take());
        ctx_     = std::make_unique<ExecutionContext>(*bpm_, *catalog_);
    }

    void TearDown() override {
        ctx_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        fs::remove_all(test_dir_);
    }

    // Throws away every cached page, the page directory, and the disk manager,
    // then rebuilds everything on top of a cold buffer pool -- a genuine
    // process restart, not just an empty cache. Exercises the
    // SystemCatalog::open path too, which SetUp's bootstrap() never touches.
    //
    // Recreating directory_ and dm_ (rather than just bpm_) is the point: it is
    // what proves ArrayPageDirectory's file-name registry survives a restart
    // (see docs/bugs/001-page-directory-file-registry-not-persisted.md). Before
    // that fix, this method deliberately kept the ArrayPageDirectory instance
    // alive because its name registry was in-memory only and a real reopen
    // could not resolve a named table file.
    void recycleBufferPool() {
        ASSERT_TRUE(bpm_->flushAll().isOk());
        ctx_.reset();
        catalog_.reset();
        bpm_.reset();       // the destructor flushes anything still dirty
        directory_.reset();
        dm_.reset();        // must go too, or its cached fstreams mask a cold read

        dm_ = std::make_unique<DiskManager>();
        auto directory_result = ArrayPageDirectory::open(*dm_, test_dir_);
        ASSERT_TRUE(directory_result.isOk()) << directory_result.error().message;
        directory_ = directory_result.take();
        bpm_       = std::make_unique<BufferPoolManager>(16, *dm_, *directory_, NO_FLUSHER);

        auto catalog_result = SystemCatalog::open(*bpm_);
        ASSERT_TRUE(catalog_result.isOk()) << catalog_result.error().message;
        catalog_ = std::make_unique<SystemCatalog>(catalog_result.take());
        ctx_     = std::make_unique<ExecutionContext>(*bpm_, *catalog_);
    }

    // ── schema / table factories ─────────────────────────────────────────────

    // id: INT32, name: VARCHAR(32), balance: DOUBLE, active: BOOLEAN
    static Schema usersSchema() {
        auto result = Schema::create({
            Column{"id",      ColumnType::INT32,   0},
            Column{"name",    ColumnType::VARCHAR, 32},
            Column{"balance", ColumnType::DOUBLE,  0},
            Column{"active",  ColumnType::BOOLEAN, 0},
        });
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // id: INT32, code: CHAR(8) -- the fixed-size path, where every row is exactly
    // the same width and TableHeap::updateRow can always rewrite in place.
    static Schema codesSchema() {
        auto result = Schema::create({
            Column{"id",   ColumnType::INT32, 0},
            Column{"code", ColumnType::CHAR,  8},
        });
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // Creates the TableHeap AND registers it, i.e. everything a real DDL path
    // would do, so a plan can find the table by name alone.
    void createTable(const std::string& table_name, const std::string& file_name,
                     const Schema& schema) {
        auto heap_result = TableHeap::create(*bpm_, schema, file_name);
        ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap heap = heap_result.take();

        auto register_result =
            catalog_->registerTable(table_name, file_name, heap.tableId(), schema);
        ASSERT_TRUE(register_result.isOk()) << register_result.error().message;
    }

    void createUsersTable() { createTable("users", "table_users", usersSchema()); }

    TableRef usersRef() {
        auto result = resolveTable(*catalog_, "users");
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    TableRef tableRef(const std::string& table_name) {
        auto result = resolveTable(*catalog_, table_name);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // Rows are {i, "user_i", i * 100.0, i % 2 == 0} for i in [0, n).
    // Written through the shared ExecutionContext heap so that nothing else in
    // the process holds a second TableHeap on the same table.
    std::vector<RID> seedUsers(int n) {
        TableHeap*       heap = usersHeap();
        std::vector<RID> rids;
        for (int i = 0; i < n; ++i) {
            Row row(std::vector<Value>{int32_t{i}, "user_" + std::to_string(i),
                                       static_cast<double>(i) * 100.0, i % 2 == 0});
            auto insert_result = heap->insertRow(row);
            EXPECT_TRUE(insert_result.isOk()) << insert_result.error().message;
            rids.push_back(insert_result.take());
        }
        return rids;
    }

    TableHeap* usersHeap() {
        auto result = ctx_->tableHeap(usersRef());
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    std::size_t liveRowCount(const std::string& table_name) {
        auto        heap_result = ctx_->tableHeap(tableRef(table_name));
        EXPECT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap*  heap = heap_result.take();
        std::size_t n    = 0;
        for (auto it = heap->begin(); it.isValid(); it.next()) {
            ++n;
        }
        return n;
    }

    // ── expression sugar ─────────────────────────────────────────────────────

    static AbstractExpression::Ref col(const Schema& schema, const std::string& name) {
        auto result = ColumnValueExpression::create(schema, name);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    static AbstractExpression::Ref lit(Value value) {
        return ConstantExpression::create(std::move(value));
    }

    static AbstractExpression::Ref cmp(ComparisonType op, AbstractExpression::Ref left,
                                       AbstractExpression::Ref right) {
        auto result = ComparisonExpression::create(op, std::move(left), std::move(right));
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // ── plan sugar ───────────────────────────────────────────────────────────

    AbstractPlanNode::Ref scanOf(const std::string& table_name) {
        auto result = SeqScanPlanNode::create(*catalog_, table_name);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    static AbstractPlanNode::Ref filterOf(AbstractPlanNode::Ref   child,
                                          AbstractExpression::Ref predicate) {
        auto result = FilterPlanNode::create(std::move(child), std::move(predicate));
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    static AbstractPlanNode::Ref projectOf(AbstractPlanNode::Ref                child,
                                           std::vector<AbstractExpression::Ref> expressions,
                                           std::vector<std::string>             aliases) {
        auto result = ProjectPlanNode::create(std::move(child), std::move(expressions),
                                              std::move(aliases));
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // Builds one expression into a single-element vector; std::vector's
    // initializer_list constructor copies, which move-only Refs cannot do.
    static std::vector<AbstractExpression::Ref> exprs(AbstractExpression::Ref one) {
        std::vector<AbstractExpression::Ref> list;
        list.push_back(std::move(one));
        return list;
    }

    static std::vector<AbstractExpression::Ref> exprs(AbstractExpression::Ref first,
                                                      AbstractExpression::Ref second) {
        std::vector<AbstractExpression::Ref> list;
        list.push_back(std::move(first));
        list.push_back(std::move(second));
        return list;
    }

    static std::vector<SetClause> setClauses(std::size_t             column_index,
                                             AbstractExpression::Ref expression) {
        std::vector<SetClause> clauses;
        clauses.push_back(SetClause{column_index, std::move(expression)});
        return clauses;
    }

    // ── drain helpers ────────────────────────────────────────────────────────

    AbstractExecutor::Ref build(const AbstractPlanNode& plan) {
        auto result = buildExecutor(ctx_.get(), &plan);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // init() + pull to exhaustion. Asserts every step succeeded AND that the
    // pipeline actually terminated.
    static std::vector<Tuple> collectAll(AbstractExecutor& executor) {
        std::vector<Tuple> tuples;

        auto init_result = executor.init();
        EXPECT_TRUE(init_result.isOk()) << init_result.error().message;
        if (init_result.isErr()) {
            return tuples;
        }

        Tuple tuple;
        while (tuples.size() <= MAX_TUPLES_DRAINED) {
            auto has_tuple = executor.next(&tuple);
            EXPECT_TRUE(has_tuple.isOk()) << has_tuple.error().message;
            if (has_tuple.isErr() || !has_tuple.value()) {
                return tuples;
            }
            tuples.push_back(tuple);
        }

        ADD_FAILURE() << "executor produced more than " << MAX_TUPLES_DRAINED
                      << " tuples; the pipeline does not terminate";
        return tuples;
    }

    // Drains until the first error and hands it back.
    static Error drainUntilError(AbstractExecutor& executor) {
        auto init_result = executor.init();
        if (init_result.isErr()) {
            return init_result.error();
        }
        Tuple tuple;
        for (std::size_t i = 0; i <= MAX_TUPLES_DRAINED; ++i) {
            auto has_tuple = executor.next(&tuple);
            if (has_tuple.isErr()) {
                return has_tuple.error();
            }
            if (!has_tuple.value()) {
                break;
            }
        }
        ADD_FAILURE() << "expected the pipeline to fail, but it drained cleanly";
        return Error{Error::Code::ReadFailed, "no error was produced"};
    }

    // Runs a plan end-to-end and returns the single affected-row count a DML
    // pipeline emits.
    int64_t runDml(const AbstractPlanNode& plan) {
        ExecutionEngine engine(ctx_.get());
        auto            result = engine.execute(&plan);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        if (result.isErr()) {
            return -1;
        }
        auto rows = result.take();
        EXPECT_EQ(rows.size(), 1u);
        if (rows.size() != 1) {
            return -1;
        }
        return std::get<int64_t>(rows[0].get(0));
    }

    static std::vector<int32_t> intsAt(const std::vector<Tuple>& tuples, std::size_t column) {
        std::vector<int32_t> values;
        for (const auto& tuple : tuples) {
            values.push_back(std::get<int32_t>(tuple.row.get(column)));
        }
        return values;
    }

    static std::vector<std::string> stringsAt(const std::vector<Tuple>& tuples,
                                              std::size_t               column) {
        std::vector<std::string> values;
        for (const auto& tuple : tuples) {
            values.push_back(std::get<std::string>(tuple.row.get(column)));
        }
        return values;
    }

    fs::path                            test_dir_;
    // A pointer, not a plain member: recycleBufferPool() destroys and
    // recreates it to force a genuine cold start, and reusing a live
    // DiskManager would keep its cached fstream handles open -- the reopen
    // path would never actually re-read anything from disk.
    std::unique_ptr<DiskManager>        dm_;
    std::unique_ptr<ArrayPageDirectory> directory_;
    std::unique_ptr<BufferPoolManager>  bpm_;
    std::unique_ptr<SystemCatalog>      catalog_;
    std::unique_ptr<ExecutionContext>   ctx_;
};

// ─── ExecutionContext ────────────────────────────────────────────────────────

TEST_F(ExecutorTest, TheContextHandsOutOneTableHeapPerTable) {
    // Not a caching nicety: two TableHeaps on one table each cache last_page_id_,
    // and the first append through one silently truncates the other's page chain.
    createUsersTable();
    const TableRef users = usersRef();

    auto first  = ctx_->tableHeap(users);
    auto second = ctx_->tableHeap(users);
    ASSERT_TRUE(first.isOk()) << first.error().message;
    ASSERT_TRUE(second.isOk()) << second.error().message;
    EXPECT_EQ(first.value(), second.value());
}

TEST_F(ExecutorTest, ResolvingAnUnregisteredTableFails) {
    auto result = resolveTable(*catalog_, "nonexistent");
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TableNotFound);
}

// ─── Plan nodes ──────────────────────────────────────────────────────────────

TEST_F(ExecutorTest, SeqScanPlanNodeOutputSchemaMatchesTheCatalogSchema) {
    createUsersTable();
    auto plan = scanOf("users");

    ASSERT_EQ(plan->outputSchema().columnCount(), 4u);
    EXPECT_EQ(plan->outputSchema().columns()[1].name, "name");
    EXPECT_EQ(plan->outputSchema().columns()[1].type, ColumnType::VARCHAR);
    EXPECT_EQ(plan->outputSchema().columns()[1].length, 32u);
    EXPECT_EQ(plan->childCount(), 0u);
}

TEST_F(ExecutorTest, SeqScanPlanNodeOnAnUnregisteredTableFails) {
    auto result = SeqScanPlanNode::create(*catalog_, "nonexistent");
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TableNotFound);
}

TEST_F(ExecutorTest, FilterPlanNodeInheritsItsChildOutputSchema) {
    createUsersTable();
    const Schema schema = usersSchema();
    auto plan = filterOf(scanOf("users"),
                         cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{0}})));

    EXPECT_EQ(plan->outputSchema().columnCount(), 4u);
    EXPECT_EQ(plan->childCount(), 1u);
    EXPECT_EQ(plan->childAt(0)->type(), PlanNodeType::SeqScan);
}

TEST_F(ExecutorTest, FilterPlanNodeWithANonBooleanPredicateIsRejected) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto result = FilterPlanNode::create(scanOf("users"), col(schema, "id"));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST_F(ExecutorTest, ProjectPlanNodeDerivesItsOutputSchemaFromTheProjectedExpressions) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto plan = projectOf(scanOf("users"), exprs(col(schema, "name"), col(schema, "id")),
                          {"name", "id"});

    ASSERT_EQ(plan->outputSchema().columnCount(), 2u);
    EXPECT_EQ(plan->outputSchema().columns()[0].name, "name");
    EXPECT_EQ(plan->outputSchema().columns()[0].type, ColumnType::VARCHAR);
    EXPECT_EQ(plan->outputSchema().columns()[1].name, "id");
    EXPECT_EQ(plan->outputSchema().columns()[1].type, ColumnType::INT32);
}

TEST_F(ExecutorTest, ProjectPlanNodeWithNoExpressionsIsRejected) {
    createUsersTable();

    auto result = ProjectPlanNode::create(scanOf("users"), {}, {});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, ProjectPlanNodeWithMismatchedAliasCountIsRejected) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto result = ProjectPlanNode::create(scanOf("users"), exprs(col(schema, "id")),
                                          {"a", "b"});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, ProjectPlanNodeWithDuplicateAliasesIsRejected) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto result = ProjectPlanNode::create(scanOf("users"),
                                          exprs(col(schema, "id"), col(schema, "id")),
                                          {"id", "id"});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST_F(ExecutorTest, InsertPlanNodeWithNoRowsIsRejected) {
    createUsersTable();

    auto result = InsertPlanNode::create(usersRef(), std::vector<Row>{});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, InsertSelectWithAMismatchedChildSchemaIsRejected) {
    createUsersTable();
    createTable("codes", "table_codes", codesSchema());

    auto result = InsertPlanNode::create(usersRef(), scanOf("codes"));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST_F(ExecutorTest, UpdatePlanNodeWithADuplicateSetColumnIsRejected) {
    createUsersTable();

    std::vector<SetClause> clauses;
    clauses.push_back(SetClause{0, lit(Value{int32_t{1}})});
    clauses.push_back(SetClause{0, lit(Value{int32_t{2}})});

    auto result = UpdatePlanNode::create(usersRef(), scanOf("users"), std::move(clauses));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, UpdatePlanNodeWithAnOutOfRangeSetColumnIsRejected) {
    createUsersTable();

    auto result = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                         setClauses(99, lit(Value{int32_t{1}})));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, UpdatePlanNodeAssigningAStringToADoubleColumnIsRejected) {
    createUsersTable();

    auto result = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                         setClauses(2, lit(Value{std::string{"nope"}})));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST_F(ExecutorTest, UpdateBelowAProjectIsRejected) {
    // A projected tuple carries no RID, so an UPDATE above one would have nothing
    // to write back to.
    createUsersTable();
    const Schema schema = usersSchema();

    auto projection = projectOf(scanOf("users"), exprs(col(schema, "id")), {"id"});
    auto result     = UpdatePlanNode::create(usersRef(), std::move(projection),
                                             setClauses(0, lit(Value{int32_t{1}})));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST_F(ExecutorTest, DeleteBelowAProjectIsRejected) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto projection = projectOf(scanOf("users"), exprs(col(schema, "id")), {"id"});
    auto result     = DeletePlanNode::create(usersRef(), std::move(projection));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

// ─── SeqScanExecutor ─────────────────────────────────────────────────────────

TEST_F(ExecutorTest, SeqScanReturnsEveryRowInInsertionOrder) {
    createUsersTable();
    seedUsers(5);

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 5u);
    EXPECT_EQ(intsAt(tuples, 0), (std::vector<int32_t>{0, 1, 2, 3, 4}));
    EXPECT_EQ(stringsAt(tuples, 1)[3], "user_3");
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[2].row.get(2)), 200.0);
    EXPECT_TRUE(std::get<bool>(tuples[4].row.get(3)));
}

TEST_F(ExecutorTest, SeqScanOnAnEmptyTableReturnsNoTuples) {
    createUsersTable();

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, SeqScanSkipsDeletedRows) {
    createUsersTable();
    std::vector<RID> rids = seedUsers(5);
    ASSERT_TRUE(usersHeap()->deleteRow(rids[2]).isOk());

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    EXPECT_EQ(intsAt(tuples, 0), (std::vector<int32_t>{0, 1, 3, 4}));
}

TEST_F(ExecutorTest, SeqScanSpansMultipleDataPages) {
    createUsersTable();
    constexpr int kRowCount = 200;
    seedUsers(kRowCount);

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), static_cast<std::size_t>(kRowCount));
    EXPECT_EQ(std::get<int32_t>(tuples.back().row.get(0)), kRowCount - 1);

    // More than one page really was involved -- otherwise this test proves nothing.
    EXPECT_NE(tuples.front().rid.page_id, tuples.back().rid.page_id);
}

TEST_F(ExecutorTest, SeqScanAttachesTheCorrectRidToEveryTuple) {
    // Every DML executor depends on this being right.
    createUsersTable();
    std::vector<RID> expected = seedUsers(5);

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), expected.size());
    for (std::size_t i = 0; i < tuples.size(); ++i) {
        EXPECT_TRUE(tuples[i].rid == expected[i]) << "tuple " << i;
    }
}

TEST_F(ExecutorTest, SeqScanNextBeforeInitFails) {
    createUsersTable();
    seedUsers(1);

    auto  plan     = scanOf("users");
    auto  executor = build(*plan);
    Tuple tuple;
    auto  result = executor->next(&tuple);

    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ExecutorNotInitialized);
}

TEST_F(ExecutorTest, SeqScanKeepsIteratingCorrectlyAcrossPagesAfterInitReturns) {
    // The iterator borrows a `const Schema*` that points into the TableHeap. If
    // the heap were a local in init(), this would be a use-after-free the moment
    // the scan crossed onto a second page.
    createUsersTable();
    seedUsers(200);

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    ASSERT_TRUE(executor->init().isOk());

    Tuple       tuple;
    std::size_t seen = 0;
    for (;;) {
        auto has_tuple = executor->next(&tuple);
        ASSERT_TRUE(has_tuple.isOk()) << has_tuple.error().message;
        if (!has_tuple.value()) {
            break;
        }
        EXPECT_EQ(std::get<int32_t>(tuple.row.get(0)), static_cast<int32_t>(seen));
        ++seen;
    }
    EXPECT_EQ(seen, 200u);
}

// ─── SeqScan with a pushed-down predicate (no transaction) ──────────────────

TEST_F(ExecutorTest, SeqScanPlanNodeCarriesItsPredicateAndLockMode) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto plain = SeqScanPlanNode::create(tableRef("users"));
    ASSERT_TRUE(plain.isOk());
    const auto* plain_scan = static_cast<const SeqScanPlanNode*>(plain.value().get());
    EXPECT_EQ(plain_scan->predicate(), nullptr);
    EXPECT_EQ(plain_scan->rowLockMode(), transaction::LockMode::S);

    auto filtered = SeqScanPlanNode::create(
        tableRef("users"), cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{1}})),
        transaction::LockMode::X);
    ASSERT_TRUE(filtered.isOk());
    const auto* scan = static_cast<const SeqScanPlanNode*>(filtered.value().get());
    EXPECT_NE(scan->predicate(), nullptr);
    EXPECT_EQ(scan->rowLockMode(), transaction::LockMode::X);
    EXPECT_EQ(scan->outputSchema().columnCount(), 4u);
}

TEST_F(ExecutorTest, SeqScanPlanNodeRejectsABadPredicateOrLockMode) {
    createUsersTable();
    const Schema schema = usersSchema();

    auto non_boolean = SeqScanPlanNode::create(tableRef("users"), col(schema, "id"));
    ASSERT_TRUE(non_boolean.isErr());
    EXPECT_EQ(non_boolean.error().code, Error::Code::TypeMismatch);

    auto bad_mode = SeqScanPlanNode::create(tableRef("users"), nullptr, transaction::LockMode::IX);
    ASSERT_TRUE(bad_mode.isErr());
    EXPECT_EQ(bad_mode.error().code, Error::Code::PlanInvalid);
}

TEST_F(ExecutorTest, SeqScanWithAPredicateReturnsOnlyMatchingRowsWithTheirRids) {
    createUsersTable();
    auto rids = seedUsers(6); // balances 0, 100, ..., 500
    const Schema schema = usersSchema();

    auto plan = SeqScanPlanNode::create(
        tableRef("users"), cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{250.0})));
    ASSERT_TRUE(plan.isOk());
    auto executor = build(*plan.value());
    auto tuples   = collectAll(*executor);

    EXPECT_EQ(intsAt(tuples, 0), (std::vector<int32_t>{3, 4, 5}));
    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_TRUE(tuples[0].rid == rids[3]);
    EXPECT_TRUE(tuples[2].rid == rids[5]);
}

TEST_F(ExecutorTest, SeqScanPredicateErrorsPropagate) {
    createUsersTable();
    seedUsers(2);
    const Schema schema = usersSchema();

    // A string compared with a number only fails per row, at run time.
    auto plan = SeqScanPlanNode::create(
        tableRef("users"), cmp(ComparisonType::EQ, col(schema, "name"), lit(Value{int32_t{1}})));
    ASSERT_TRUE(plan.isOk());
    auto executor = build(*plan.value());
    ASSERT_TRUE(executor->init().isOk());
    Tuple tuple;
    auto  next = executor->next(&tuple);
    ASSERT_TRUE(next.isErr());
    EXPECT_EQ(next.error().code, Error::Code::TypeMismatch);
}

// ─── FilterExecutor ──────────────────────────────────────────────────────────

TEST_F(ExecutorTest, FilterPassesOnlyMatchingTuples) {
    createUsersTable();
    seedUsers(5); // balances 0, 100, 200, 300, 400

    const Schema schema = usersSchema();
    auto plan = filterOf(scanOf("users"),
                         cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{250.0})));
    auto executor = build(*plan);

    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{3, 4}));
}

TEST_F(ExecutorTest, FilterWithAnAlwaysTruePredicatePassesEverything) {
    createUsersTable();
    seedUsers(5);

    auto plan     = filterOf(scanOf("users"), lit(Value{true}));
    auto executor = build(*plan);
    EXPECT_EQ(collectAll(*executor).size(), 5u);
}

TEST_F(ExecutorTest, FilterWithAnAlwaysFalsePredicateReturnsNoTuples) {
    createUsersTable();
    seedUsers(5);

    auto plan     = filterOf(scanOf("users"), lit(Value{false}));
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, FilterOnAnEmptyChildReturnsNoTuples) {
    createUsersTable();

    auto plan     = filterOf(scanOf("users"), lit(Value{true}));
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, FilterPreservesTheRidOfThePassingTuple) {
    createUsersTable();
    std::vector<RID> rids = seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = filterOf(scanOf("users"),
                         cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{3}})));
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_TRUE(tuples[0].rid == rids[3]);
}

TEST_F(ExecutorTest, FilterOnAConjunctivePredicateEvaluatesBothConditions) {
    createUsersTable();
    seedUsers(5); // active is true for even ids

    const Schema schema = usersSchema();
    auto conjunction = LogicExpression::create(
        LogicType::AND,
        cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{100.0})),
        cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{true})));
    ASSERT_TRUE(conjunction.isOk()) << conjunction.error().message;

    auto plan     = filterOf(scanOf("users"), conjunction.take());
    auto executor = build(*plan);

    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{2, 4}));
}

TEST_F(ExecutorTest, FilterWithATypeMismatchedPredicateFails) {
    // The failure mode that matters: a filter treating an evaluation error as
    // "no match" would silently return an empty result set instead of an error.
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = filterOf(scanOf("users"), cmp(ComparisonType::EQ, col(schema, "id"),
                                              lit(Value{std::string{"five"}})));
    auto executor = build(*plan);

    const Error error = drainUntilError(*executor);
    EXPECT_EQ(error.code, Error::Code::TypeMismatch);
}

TEST_F(ExecutorTest, FilterStackedOnFilterAppliesBothPredicates) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto inner = filterOf(scanOf("users"),
                          cmp(ComparisonType::GE, col(schema, "id"), lit(Value{int32_t{1}})));
    auto outer = filterOf(std::move(inner),
                          cmp(ComparisonType::LE, col(schema, "id"), lit(Value{int32_t{3}})));
    auto executor = build(*outer);

    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{1, 2, 3}));
}

// ─── ProjectExecutor ─────────────────────────────────────────────────────────

TEST_F(ExecutorTest, ProjectEmitsOnlyTheSelectedColumns) {
    createUsersTable();
    seedUsers(3);

    const Schema schema = usersSchema();
    auto plan     = projectOf(scanOf("users"), exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_EQ(tuples[0].row.values().size(), 1u);
    EXPECT_EQ(stringsAt(tuples, 0), (std::vector<std::string>{"user_0", "user_1", "user_2"}));
}

TEST_F(ExecutorTest, ProjectCanReorderColumns) {
    createUsersTable();
    seedUsers(2);

    const Schema schema = usersSchema();
    auto plan = projectOf(scanOf("users"), exprs(col(schema, "balance"), col(schema, "id")),
                          {"balance", "id"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 2u);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[1].row.get(0)), 100.0);
    EXPECT_EQ(std::get<int32_t>(tuples[1].row.get(1)), 1);
}

TEST_F(ExecutorTest, ProjectCanDuplicateAColumnUnderDistinctAliases) {
    createUsersTable();
    seedUsers(1);

    const Schema schema = usersSchema();
    auto plan = projectOf(scanOf("users"), exprs(col(schema, "id"), col(schema, "id")),
                          {"id", "id_again"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(0)), 0);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(1)), 0);
}

TEST_F(ExecutorTest, ProjectCanEmitAConstantAndAComputedComparison) {
    createUsersTable();
    seedUsers(3); // balances 0, 100, 200

    const Schema schema = usersSchema();
    auto plan = projectOf(
        scanOf("users"),
        exprs(lit(Value{int32_t{7}}),
              cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{50.0}))),
        {"seven", "rich"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_EQ(plan->outputSchema().columns()[1].type, ColumnType::BOOLEAN);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(0)), 7);
    EXPECT_FALSE(std::get<bool>(tuples[0].row.get(1)));
    EXPECT_TRUE(std::get<bool>(tuples[2].row.get(1)));
}

TEST_F(ExecutorTest, ProjectCanEmitAnArithmeticExpression) {
    createUsersTable();
    seedUsers(3); // balances 0, 100, 200

    const Schema schema = usersSchema();
    auto doubled = ArithmeticExpression::create(ArithmeticType::MUL, col(schema, "balance"),
                                                lit(Value{2.0}));
    ASSERT_TRUE(doubled.isOk()) << doubled.error().message;

    auto plan     = projectOf(scanOf("users"), exprs(doubled.take()), {"twice_balance"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[2].row.get(0)), 400.0);
}

TEST_F(ExecutorTest, ProjectOnAnEmptyChildReturnsNoTuples) {
    createUsersTable();

    const Schema schema = usersSchema();
    auto plan     = projectOf(scanOf("users"), exprs(col(schema, "id")), {"id"});
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, ProjectedTuplesCarryNoRid) {
    createUsersTable();
    seedUsers(2);

    const Schema schema = usersSchema();
    auto plan     = projectOf(scanOf("users"), exprs(col(schema, "id")), {"id"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 2u);
    for (const auto& tuple : tuples) {
        EXPECT_EQ(tuple.rid.page_id, INVALID_LOGICAL_PAGE_ID);
    }
}

// ─── Composition: SeqScan → Filter → Project ─────────────────────────────────

TEST_F(ExecutorTest, SeqScanFilterProjectReturnsTheProjectedMatchingRows) {
    // The direct successor to SystemCatalogTest's
    // QueryExecutorLooksUpColumnByNameThenScansFirstRows: the same query, now
    // assembled from plan nodes instead of hand-rolled in the test body.
    //
    //   SELECT name FROM users WHERE balance > 150.0
    createUsersTable();
    seedUsers(5); // balances 0, 100, 200, 300, 400

    const Schema schema = usersSchema();
    auto plan = projectOf(
        filterOf(scanOf("users"),
                 cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{150.0}))),
        exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);

    EXPECT_EQ(stringsAt(collectAll(*executor), 0),
              (std::vector<std::string>{"user_2", "user_3", "user_4"}));
}

TEST_F(ExecutorTest, TheExecutionEngineDrainsAWholePipeline) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = projectOf(
        filterOf(scanOf("users"),
                 cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{150.0}))),
        exprs(col(schema, "name")), {"name"});

    ExecutionEngine engine(ctx_.get());
    auto            result = engine.execute(plan.get());
    ASSERT_TRUE(result.isOk()) << result.error().message;

    auto rows = result.take();
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(std::get<std::string>(rows[0].get(0)), "user_2");
}

TEST_F(ExecutorTest, SeqScanFilterProjectOnAnEmptyTableReturnsNoTuples) {
    createUsersTable();

    const Schema schema = usersSchema();
    auto plan = projectOf(
        filterOf(scanOf("users"),
                 cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{150.0}))),
        exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);

    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, SeqScanFilterProjectWhereNothingMatchesReturnsNoTuples) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = projectOf(
        filterOf(scanOf("users"),
                 cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{9999.0}))),
        exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);

    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(ExecutorTest, AFilterAboveAProjectResolvesAgainstTheProjectedSchema) {
    // Pins which schema an upper operator's column indices bind against: the
    // child's OUTPUT schema, not the base table's. Getting this wrong yields
    // off-by-one column reads that produce plausible wrong answers.
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto projection = projectOf(scanOf("users"),
                                exprs(col(schema, "balance"), col(schema, "id")),
                                {"balance", "id"});
    const Schema& projected = projection->outputSchema();

    auto plan = filterOf(std::move(projection),
                         cmp(ComparisonType::GE, col(projected, "id"), lit(Value{int32_t{3}})));
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 2u);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(1)), 3);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[0].row.get(0)), 300.0);
}

// ─── InsertExecutor ──────────────────────────────────────────────────────────

TEST_F(ExecutorTest, InsertExecutorInsertsItsLiteralRows) {
    createUsersTable();

    std::vector<Row> rows{
        Row(std::vector<Value>{int32_t{1}, std::string{"a"}, 1.0, true}),
        Row(std::vector<Value>{int32_t{2}, std::string{"b"}, 2.0, false}),
        Row(std::vector<Value>{int32_t{3}, std::string{"c"}, 3.0, true}),
    };
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto insert = plan.take();

    EXPECT_EQ(runDml(*insert), 3);
    EXPECT_EQ(liveRowCount("users"), 3u);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{1, 2, 3}));
}

TEST_F(ExecutorTest, InsertExecutorOutputSchemaIsASingleAffectedRowsColumn) {
    createUsersTable();

    std::vector<Row> rows{Row(std::vector<Value>{int32_t{1}, std::string{"a"}, 1.0, true})};
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    const Schema& schema = plan.value()->outputSchema();
    ASSERT_EQ(schema.columnCount(), 1u);
    EXPECT_EQ(schema.columns()[0].name, AFFECTED_ROWS_COLUMN);
    EXPECT_EQ(schema.columns()[0].type, ColumnType::INT64);
}

TEST_F(ExecutorTest, InsertExecutorWidensAnIntegerLiteralIntoADoubleColumn) {
    createUsersTable();

    // balance is DOUBLE but the literal is an int32; coerceTo widens it rather
    // than making the caller spell out 5.0.
    std::vector<Row> rows{Row(std::vector<Value>{int32_t{1}, std::string{"a"}, int32_t{5}, true})};
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 1);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);
    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[0].row.get(2)), 5.0);
}

TEST_F(ExecutorTest, InsertSelectCopiesRowsFromAChildExecutor) {
    createUsersTable();
    createTable("users_archive", "table_users_archive", usersSchema());
    seedUsers(5); // active is true for even ids

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{true})));
    auto plan   = InsertPlanNode::create(tableRef("users_archive"), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 3);
    EXPECT_EQ(liveRowCount("users_archive"), 3u);
    EXPECT_EQ(liveRowCount("users"), 5u); // the source is untouched

    auto scan     = scanOf("users_archive");
    auto executor = build(*scan);
    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{0, 2, 4}));
}

TEST_F(ExecutorTest, InsertingARowWithTheWrongValueCountFails) {
    createUsersTable();

    std::vector<Row> rows{Row(std::vector<Value>{int32_t{1}, std::string{"a"}})};
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    auto executor = build(*plan.value());
    EXPECT_EQ(drainUntilError(*executor).code, Error::Code::InvalidRow);
    EXPECT_EQ(liveRowCount("users"), 0u);
}

TEST_F(ExecutorTest, InsertingARowWithAMistypedValueFails) {
    createUsersTable();

    // A string where a DOUBLE is expected: right count, wrong category.
    std::vector<Row> rows{
        Row(std::vector<Value>{int32_t{1}, std::string{"a"}, std::string{"nope"}, true})};
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    auto executor = build(*plan.value());
    EXPECT_EQ(drainUntilError(*executor).code, Error::Code::TypeMismatch);
}

TEST_F(ExecutorTest, InsertingAnOversizedVarCharFails) {
    createUsersTable();

    const std::string too_long(40, 'x'); // the column is VARCHAR(32)
    std::vector<Row>  rows{Row(std::vector<Value>{int32_t{1}, too_long, 1.0, true})};
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    auto executor = build(*plan.value());
    EXPECT_EQ(drainUntilError(*executor).code, Error::Code::RecordTooLarge);
}

// ─── DeleteExecutor ──────────────────────────────────────────────────────────

TEST_F(ExecutorTest, DeleteRemovesEveryRowItsChildProduces) {
    createUsersTable();
    seedUsers(5);

    auto plan = DeletePlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 5);
    EXPECT_EQ(liveRowCount("users"), 0u);
}

TEST_F(ExecutorTest, DeleteOnAnEmptyChildRemovesNothing) {
    createUsersTable();
    seedUsers(3);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{999}})));
    auto plan   = DeletePlanNode::create(usersRef(), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 0);
    EXPECT_EQ(liveRowCount("users"), 3u);
}

TEST_F(ExecutorTest, DeletedRowsAreGoneFromASubsequentScan) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{250.0})));
    auto plan   = DeletePlanNode::create(usersRef(), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 2);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{0, 1, 2}));
}

TEST_F(ExecutorTest, DeletingARowThatHasAlreadyGoneFails) {
    createUsersTable();
    std::vector<RID> rids = seedUsers(3);

    auto plan = DeletePlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto executor = build(*plan.value());

    // init() freezes the RID set; removing one behind the executor's back makes
    // the write phase discover a RID that is no longer live.
    ASSERT_TRUE(executor->init().isOk());
    ASSERT_TRUE(usersHeap()->deleteRow(rids[1]).isOk());

    Tuple tuple;
    auto  result = executor->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordNotFound);
}

// ─── UpdateExecutor ──────────────────────────────────────────────────────────

TEST_F(ExecutorTest, UpdateRewritesTheTargetedColumn) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{2}})));
    auto plan   = UpdatePlanNode::create(usersRef(), std::move(source),
                                         setClauses(2, lit(Value{999.0})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 1);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);
    ASSERT_EQ(tuples.size(), 5u);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[2].row.get(2)), 999.0);
}

TEST_F(ExecutorTest, UpdateLeavesUntargetedColumnsIntact) {
    createUsersTable();
    seedUsers(3);

    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(2, lit(Value{7.5})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 3);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    for (std::size_t i = 0; i < tuples.size(); ++i) {
        EXPECT_EQ(std::get<int32_t>(tuples[i].row.get(0)), static_cast<int32_t>(i));
        EXPECT_EQ(std::get<std::string>(tuples[i].row.get(1)), "user_" + std::to_string(i));
        EXPECT_DOUBLE_EQ(std::get<double>(tuples[i].row.get(2)), 7.5);
        EXPECT_EQ(std::get<bool>(tuples[i].row.get(3)), i % 2 == 0);
    }
}

TEST_F(ExecutorTest, UpdateOnAnEmptyChildChangesNothing) {
    createUsersTable();
    seedUsers(3);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{999}})));
    auto plan   = UpdatePlanNode::create(usersRef(), std::move(source),
                                         setClauses(2, lit(Value{1.0})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 0);
}

TEST_F(ExecutorTest, UpdateWithAnArithmeticTargetComputesFromTheOldRow) {
    createUsersTable();
    seedUsers(3); // balances 0, 100, 200

    const Schema schema = usersSchema();
    auto grown = ArithmeticExpression::create(ArithmeticType::ADD, col(schema, "balance"),
                                              lit(Value{50.0}));
    ASSERT_TRUE(grown.isOk()) << grown.error().message;

    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(2, grown.take()));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 3);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[0].row.get(2)),  50.0);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[1].row.get(2)), 150.0);
    EXPECT_DOUBLE_EQ(std::get<double>(tuples[2].row.get(2)), 250.0);
}

TEST_F(ExecutorTest, UpdateEvaluatesEverySetClauseAgainstTheOldRow) {
    // SQL semantics: `SET a = b, b = a` swaps rather than duplicating.
    createTable("pairs", "table_pairs",
                Schema::create({Column{"a", ColumnType::INT32, 0},
                                Column{"b", ColumnType::INT32, 0}})
                    .take());
    const TableRef pairs = tableRef("pairs");

    auto heap_result = ctx_->tableHeap(pairs);
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    ASSERT_TRUE(
        heap_result.value()->insertRow(Row(std::vector<Value>{int32_t{1}, int32_t{2}})).isOk());

    std::vector<SetClause> clauses;
    clauses.push_back(SetClause{0, col(pairs.schema, "b")});
    clauses.push_back(SetClause{1, col(pairs.schema, "a")});

    auto scan = SeqScanPlanNode::create(pairs);
    ASSERT_TRUE(scan.isOk()) << scan.error().message;
    auto plan = UpdatePlanNode::create(pairs, scan.take(), std::move(clauses));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 1);

    auto verify_scan = SeqScanPlanNode::create(pairs);
    ASSERT_TRUE(verify_scan.isOk()) << verify_scan.error().message;
    auto verify_plan = verify_scan.take();
    auto executor    = build(*verify_plan);
    auto tuples      = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(0)), 2);
    EXPECT_EQ(std::get<int32_t>(tuples[0].row.get(1)), 1);
}

TEST_F(ExecutorTest, UpdatingToAnOversizedVarCharFails) {
    createUsersTable();
    seedUsers(2);

    const std::string too_long(40, 'x'); // the column is VARCHAR(32)
    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(1, lit(Value{too_long})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    auto executor = build(*plan.value());
    EXPECT_EQ(drainUntilError(*executor).code, Error::Code::RecordTooLarge);
}

TEST_F(ExecutorTest, UpdatingAFixedSizeRowKeepsItsRid) {
    // With no VARCHAR column every row is exactly rowSize() bytes, so
    // TableHeap::updateRow always takes the in-place path.
    createTable("codes", "table_codes", codesSchema());
    const TableRef codes = tableRef("codes");

    auto heap_result = ctx_->tableHeap(codes);
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    auto insert_result =
        heap_result.value()->insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"aa"}}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    const RID original = insert_result.take();

    auto scan = SeqScanPlanNode::create(codes);
    ASSERT_TRUE(scan.isOk()) << scan.error().message;
    auto plan = UpdatePlanNode::create(codes, scan.take(),
                                       setClauses(1, lit(Value{std::string{"zzzzzzzz"}})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 1);

    auto verify = SeqScanPlanNode::create(codes);
    ASSERT_TRUE(verify.isOk()) << verify.error().message;
    auto verify_plan = verify.take();
    auto executor    = build(*verify_plan);
    auto tuples      = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_TRUE(tuples[0].rid == original) << "a fixed-size update must not relocate the row";
    EXPECT_EQ(std::get<std::string>(tuples[0].row.get(1)), "zzzzzzzz");
}

// ─── DML pipelines ───────────────────────────────────────────────────────────

TEST_F(ExecutorTest, SeqScanFilterDeleteRemovesOnlyTheMatchingRows) {
    // DELETE FROM users WHERE balance > 250.0
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{250.0})));
    auto plan   = DeletePlanNode::create(usersRef(), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 2);
    EXPECT_EQ(liveRowCount("users"), 3u);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{0, 1, 2}));
}

TEST_F(ExecutorTest, SeqScanFilterUpdateRewritesOnlyTheMatchingRows) {
    // UPDATE users SET active = false WHERE id < 2
    createUsersTable();
    seedUsers(5); // active is true for even ids

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::LT, col(schema, "id"), lit(Value{int32_t{2}})));
    auto plan   = UpdatePlanNode::create(usersRef(), std::move(source),
                                         setClauses(3, lit(Value{false})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 2);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 5u);
    EXPECT_FALSE(std::get<bool>(tuples[0].row.get(3)));
    EXPECT_FALSE(std::get<bool>(tuples[1].row.get(3)));
    EXPECT_TRUE(std::get<bool>(tuples[2].row.get(3)));  // untouched
    EXPECT_FALSE(std::get<bool>(tuples[3].row.get(3))); // untouched, was already false
    EXPECT_TRUE(std::get<bool>(tuples[4].row.get(3)));  // untouched
}

TEST_F(ExecutorTest, SeqScanFilterDeleteWithNoMatchesIsANoOp) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{9999.0})));
    auto plan   = DeletePlanNode::create(usersRef(), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), 0);
    EXPECT_EQ(liveRowCount("users"), 5u);
}

// ─── The Halloween problem ───────────────────────────────────────────────────

TEST_F(ExecutorTest, UpdateWhosePredicateStillMatchesAffectsEachRowExactlyOnce) {
    // The headline case. The predicate still matches every row AFTER the write,
    // so a streaming update that re-visited its own output would never stop.
    // MAX_TUPLES_DRAINED turns that runaway into a fast failure instead of a hang.
    createUsersTable();
    constexpr int kRowCount = 5;
    seedUsers(kRowCount); // balances 0, 100, 200, 300, 400

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::LT, col(schema, "balance"), lit(Value{10000.0})));
    auto plan   = UpdatePlanNode::create(usersRef(), std::move(source),
                                         setClauses(2, lit(Value{1.0})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), kRowCount);
    EXPECT_EQ(liveRowCount("users"), static_cast<std::size_t>(kRowCount));

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);
    ASSERT_EQ(tuples.size(), static_cast<std::size_t>(kRowCount));
    for (const auto& tuple : tuples) {
        EXPECT_DOUBLE_EQ(std::get<double>(tuple.row.get(2)), 1.0);
    }
}

TEST_F(ExecutorTest, UpdateThatGrowsEveryRowStillAffectsEachRowExactlyOnce) {
    // The VARCHAR variant: the new name cannot fit the old slot, so every row
    // must relocate -- which is exactly what puts a rewritten row back in front
    // of a naive scan cursor.
    createUsersTable();
    constexpr int kRowCount = 20;
    seedUsers(kRowCount); // names are "user_0" .. "user_19", all short

    const std::string long_name(32, 'z');
    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(1, lit(Value{long_name})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), kRowCount);
    EXPECT_EQ(liveRowCount("users"), static_cast<std::size_t>(kRowCount));

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);
    ASSERT_EQ(tuples.size(), static_cast<std::size_t>(kRowCount));
    for (const auto& tuple : tuples) {
        EXPECT_EQ(std::get<std::string>(tuple.row.get(1)), long_name);
    }
}

TEST_F(ExecutorTest, DeleteWhileScanningVisitsEveryRowExactlyOnce) {
    createUsersTable();
    constexpr int kRowCount = 50; // enough to span more than one page
    seedUsers(kRowCount);

    auto plan = DeletePlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), kRowCount);
    EXPECT_EQ(liveRowCount("users"), 0u);
}

TEST_F(ExecutorTest, InsertIntoTheTableBeingScannedDoesNotFeedTheScanItsOwnOutput) {
    // insertRow always appends to the last page, which the scan below has not
    // reached yet -- so a streaming INSERT ... SELECT over the same table would
    // read back its own writes forever.
    createUsersTable();
    constexpr int kRowCount = 10;
    seedUsers(kRowCount);

    auto plan = InsertPlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;

    EXPECT_EQ(runDml(*plan.value()), kRowCount);
    EXPECT_EQ(liveRowCount("users"), static_cast<std::size_t>(2 * kRowCount));
}

// ─── VARCHAR and CHAR handling ───────────────────────────────────────────────

TEST_F(ExecutorTest, FilterOnAVarCharColumnMatchesOnValue) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = filterOf(scanOf("users"), cmp(ComparisonType::EQ, col(schema, "name"),
                                              lit(Value{std::string{"user_3"}})));
    auto executor = build(*plan);

    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{3}));
}

TEST_F(ExecutorTest, FilterOnACharColumnMatchesTheTrimmedValueNotThePadding) {
    createTable("codes", "table_codes", codesSchema());
    const TableRef codes = tableRef("codes");

    auto heap_result = ctx_->tableHeap(codes);
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    ASSERT_TRUE(
        heap_result.value()->insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"ab"}}))
            .isOk());
    ASSERT_TRUE(heap_result.value()
                    ->insertRow(Row(std::vector<Value>{int32_t{2}, std::string{"abcdefgh"}}))
                    .isOk());

    auto scan = SeqScanPlanNode::create(codes);
    ASSERT_TRUE(scan.isOk()) << scan.error().message;
    auto plan = filterOf(scan.take(), cmp(ComparisonType::EQ, col(codes.schema, "code"),
                                          lit(Value{std::string{"ab"}})));
    auto executor = build(*plan);

    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{1}));
}

TEST_F(ExecutorTest, ProjectingAVarCharPreservesItsExactLengthIncludingEmpty) {
    createUsersTable();
    auto heap = usersHeap();
    ASSERT_TRUE(
        heap->insertRow(Row(std::vector<Value>{int32_t{0}, std::string{}, 0.0, true})).isOk());
    ASSERT_TRUE(
        heap->insertRow(Row(std::vector<Value>{int32_t{1}, std::string(32, 'q'), 0.0, true}))
            .isOk());

    const Schema schema = usersSchema();
    auto plan     = projectOf(scanOf("users"), exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 2u);
    EXPECT_EQ(std::get<std::string>(tuples[0].row.get(0)).size(), 0u);
    EXPECT_EQ(std::get<std::string>(tuples[1].row.get(0)).size(), 32u);
}

TEST_F(ExecutorTest, UpdatingAVarCharToAShorterValueKeepsTheRowReadable) {
    createUsersTable();
    auto heap = usersHeap();
    ASSERT_TRUE(
        heap->insertRow(Row(std::vector<Value>{int32_t{1}, std::string(30, 'x'), 1.0, true}))
            .isOk());

    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(1, lit(Value{std::string{"tiny"}})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 1);

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);
    ASSERT_EQ(tuples.size(), 1u);
    EXPECT_EQ(std::get<std::string>(tuples[0].row.get(1)), "tiny");
}

TEST_F(ExecutorTest, SeqScanOverMixedLengthVarCharRowsReturnsThemAllIntact) {
    createUsersTable();
    auto heap = usersHeap();
    for (int i = 0; i < 20; ++i) {
        ASSERT_TRUE(heap->insertRow(Row(std::vector<Value>{
                                        int32_t{i}, std::string(static_cast<std::size_t>(i), 'a'),
                                        0.0, true}))
                        .isOk());
    }

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 20u);
    for (std::size_t i = 0; i < tuples.size(); ++i) {
        EXPECT_EQ(std::get<std::string>(tuples[i].row.get(1)).size(), i);
    }
}

// ─── Re-initialization ───────────────────────────────────────────────────────

TEST_F(ExecutorTest, CallingInitTwiceRescansFromTheBeginning) {
    // The contract a future nested-loop join's inner side depends on.
    createUsersTable();
    seedUsers(5);

    auto plan     = scanOf("users");
    auto executor = build(*plan);

    auto first  = collectAll(*executor);
    auto second = collectAll(*executor);

    EXPECT_EQ(intsAt(first, 0),  (std::vector<int32_t>{0, 1, 2, 3, 4}));
    EXPECT_EQ(intsAt(second, 0), (std::vector<int32_t>{0, 1, 2, 3, 4}));
}

TEST_F(ExecutorTest, ReinitializingAPipelineRescansEveryLevel) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto plan = projectOf(
        filterOf(scanOf("users"),
                 cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{150.0}))),
        exprs(col(schema, "name")), {"name"});
    auto executor = build(*plan);

    auto first  = collectAll(*executor);
    auto second = collectAll(*executor);
    EXPECT_EQ(stringsAt(first, 0), stringsAt(second, 0));
    EXPECT_EQ(first.size(), 3u);
}

TEST_F(ExecutorTest, RowsInsertedBetweenTwoInitsAppearInTheSecondScan) {
    createUsersTable();
    seedUsers(2);

    auto plan     = scanOf("users");
    auto executor = build(*plan);
    EXPECT_EQ(collectAll(*executor).size(), 2u);

    seedUsers(1); // appends a third row with id 0
    EXPECT_EQ(collectAll(*executor).size(), 3u);
}

TEST_F(ExecutorTest, ReinitializingADeleteReappliesItAndTheSecondPassIsANoOp) {
    // Pinned rather than left undefined: init() rewinds the child, which by then
    // sees no rows, so the second run reports zero rather than failing.
    createUsersTable();
    seedUsers(3);

    auto plan = DeletePlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto executor = build(*plan.value());

    auto first = collectAll(*executor);
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(std::get<int64_t>(first[0].row.get(0)), 3);

    auto second = collectAll(*executor);
    ASSERT_EQ(second.size(), 1u);
    EXPECT_EQ(std::get<int64_t>(second[0].row.get(0)), 0);
    EXPECT_EQ(liveRowCount("users"), 0u);
}

TEST_F(ExecutorTest, ADmlExecutorEmitsItsCountRowOnlyOnce) {
    createUsersTable();
    seedUsers(3);

    auto plan = DeletePlanNode::create(usersRef(), scanOf("users"));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto executor = build(*plan.value());

    ASSERT_TRUE(executor->init().isOk());
    Tuple tuple;
    auto  first = executor->next(&tuple);
    ASSERT_TRUE(first.isOk()) << first.error().message;
    EXPECT_TRUE(first.value());

    auto second = executor->next(&tuple);
    ASSERT_TRUE(second.isOk()) << second.error().message;
    EXPECT_FALSE(second.value());
}

// ─── Durability round trip ───────────────────────────────────────────────────

TEST_F(ExecutorTest, InsertedRowsSurviveAColdBufferPool) {
    createUsersTable();

    std::vector<Row> rows{
        Row(std::vector<Value>{int32_t{1}, std::string{"a"}, 1.0, true}),
        Row(std::vector<Value>{int32_t{2}, std::string{"b"}, 2.0, false}),
        Row(std::vector<Value>{int32_t{3}, std::string{"c"}, 3.0, true}),
    };
    auto plan = InsertPlanNode::create(usersRef(), std::move(rows));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 3);

    recycleBufferPool();

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    EXPECT_EQ(intsAt(tuples, 0), (std::vector<int32_t>{1, 2, 3}));
    EXPECT_EQ(std::get<std::string>(tuples[2].row.get(1)), "c");
}

TEST_F(ExecutorTest, DeletedRowsStayDeletedAcrossAColdBufferPool) {
    createUsersTable();
    seedUsers(5);

    const Schema schema = usersSchema();
    auto source = filterOf(scanOf("users"),
                           cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{250.0})));
    auto plan   = DeletePlanNode::create(usersRef(), std::move(source));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 2);

    recycleBufferPool();

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    EXPECT_EQ(intsAt(collectAll(*executor), 0), (std::vector<int32_t>{0, 1, 2}));
}

TEST_F(ExecutorTest, UpdatedValuesSurviveAColdBufferPool) {
    createUsersTable();
    seedUsers(3);

    auto plan = UpdatePlanNode::create(usersRef(), scanOf("users"),
                                       setClauses(2, lit(Value{42.5})));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    EXPECT_EQ(runDml(*plan.value()), 3);

    recycleBufferPool();

    auto scan     = scanOf("users");
    auto executor = build(*scan);
    auto tuples   = collectAll(*executor);

    ASSERT_EQ(tuples.size(), 3u);
    for (const auto& tuple : tuples) {
        EXPECT_DOUBLE_EQ(std::get<double>(tuple.row.get(2)), 42.5);
    }
}

// ─── NestedLoopJoin ──────────────────────────────────────────────────────────

class JoinTest : public ExecutorTest {
protected:
    // order_id: INT32, user_id: INT32, amount: DOUBLE
    static Schema ordersSchema() {
        auto result = Schema::create({
            Column{"order_id", ColumnType::INT32,  0},
            Column{"user_id",  ColumnType::INT32,  0},
            Column{"amount",   ColumnType::DOUBLE, 0},
        });
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // Orders {10, user 1}, {11, user 1}, {12, user 3}, {13, user 9}; the last one
    // matches no user unless at least ten users are seeded.
    void createAndSeedOrders() {
        createTable("orders", "table_orders", ordersSchema());
        auto heap_result = ctx_->tableHeap(tableRef("orders"));
        ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap* heap = heap_result.take();

        const int32_t user_ids[] = {1, 1, 3, 9};
        for (int i = 0; i < 4; ++i) {
            Row row(std::vector<Value>{int32_t{10 + i}, user_ids[i], 5.0 * (i + 1)});
            auto insert_result = heap->insertRow(row);
            ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
        }
    }

    // users JOIN orders ON users.id = orders.user_id
    AbstractPlanNode::Ref usersJoinOrders(std::size_t block_size, bool with_predicate = true) {
        auto left   = scanOf("users");
        auto right  = scanOf("orders");
        auto joined = NestedLoopJoinPlanNode::joinSchema(left->outputSchema(),
                                                         right->outputSchema());
        EXPECT_TRUE(joined.isOk()) << joined.error().message;
        const Schema schema = joined.take();

        AbstractExpression::Ref predicate;
        if (with_predicate) {
            predicate = cmp(ComparisonType::EQ, col(schema, "id"), col(schema, "user_id"));
        }
        auto result = NestedLoopJoinPlanNode::create(std::move(left), std::move(right),
                                                     std::move(predicate), block_size);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // The (user id, order id) pairs of an users-join-orders result, sorted,
    // because the join does not promise an output order.
    static std::vector<std::pair<int32_t, int32_t>> pairsOf(const std::vector<Tuple>& tuples) {
        std::vector<std::pair<int32_t, int32_t>> pairs;
        for (const auto& tuple : tuples) {
            pairs.emplace_back(std::get<int32_t>(tuple.row.get(0)),   // users.id
                               std::get<int32_t>(tuple.row.get(4)));  // orders.order_id
        }
        std::sort(pairs.begin(), pairs.end());
        return pairs;
    }
};

TEST_F(JoinTest, OutputSchemaIsTheLeftColumnsThenTheRightColumns) {
    createUsersTable();
    createAndSeedOrders();

    auto plan = usersJoinOrders(4);
    const Schema& schema = plan->outputSchema();

    ASSERT_EQ(schema.columnCount(), 7u);
    EXPECT_EQ(schema.columns()[0].name, "id");
    EXPECT_EQ(schema.columns()[3].name, "active");
    EXPECT_EQ(schema.columns()[4].name, "order_id");
    EXPECT_EQ(schema.columns()[6].name, "amount");
}

TEST_F(JoinTest, EquiJoinReturnsOnlyMatchingPairs) {
    createUsersTable();
    seedUsers(5);
    createAndSeedOrders();

    auto plan     = usersJoinOrders(128);
    auto executor = build(*plan);
    auto tuples   = collectAll(*executor);

    using Pairs = std::vector<std::pair<int32_t, int32_t>>;
    EXPECT_EQ(pairsOf(tuples), (Pairs{{1, 10}, {1, 11}, {3, 12}}));

    // Both halves of a joined row are populated from the right tables.
    for (const auto& tuple : tuples) {
        ASSERT_EQ(tuple.row.values().size(), 7u);
        EXPECT_EQ(std::get<int32_t>(tuple.row.get(0)), std::get<int32_t>(tuple.row.get(5)));
        EXPECT_EQ(tuple.rid.page_id, INVALID_LOGICAL_PAGE_ID);
    }
}

TEST_F(JoinTest, TheResultDoesNotDependOnTheBlockSize) {
    createUsersTable();
    seedUsers(5);
    createAndSeedOrders();

    using Pairs = std::vector<std::pair<int32_t, int32_t>>;
    for (std::size_t block_size : {std::size_t{1}, std::size_t{2}, std::size_t{5},
                                   std::size_t{6}, std::size_t{1000}}) {
        auto plan     = usersJoinOrders(block_size);
        auto executor = build(*plan);
        EXPECT_EQ(pairsOf(collectAll(*executor)), (Pairs{{1, 10}, {1, 11}, {3, 12}}))
            << "block size " << block_size;
    }
}

TEST_F(JoinTest, WithoutAPredicateItIsACrossJoin) {
    createUsersTable();
    seedUsers(3);
    createAndSeedOrders();

    for (std::size_t block_size : {std::size_t{1}, std::size_t{2}, std::size_t{128}}) {
        auto plan     = usersJoinOrders(block_size, /*with_predicate=*/false);
        auto executor = build(*plan);
        EXPECT_EQ(collectAll(*executor).size(), 12u) << "block size " << block_size;
    }
}

TEST_F(JoinTest, ABlockSpanningManyLeftTuplesStillMatchesEveryone) {
    // 40 users with a block of 7 puts block boundaries mid-table, and user 9
    // (the last order's owner) lands in a later block than users 1 and 3.
    createUsersTable();
    seedUsers(40);
    createAndSeedOrders();

    using Pairs = std::vector<std::pair<int32_t, int32_t>>;
    auto plan     = usersJoinOrders(7);
    auto executor = build(*plan);
    EXPECT_EQ(pairsOf(collectAll(*executor)),
              (Pairs{{1, 10}, {1, 11}, {3, 12}, {9, 13}}));
}

TEST_F(JoinTest, NothingMatchingReturnsNoTuples) {
    createUsersTable();
    seedUsers(1); // only user 0; no order belongs to it
    createAndSeedOrders();

    auto plan     = usersJoinOrders(128);
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(JoinTest, AnEmptyLeftTableReturnsNoTuples) {
    createUsersTable();
    createAndSeedOrders();

    auto plan     = usersJoinOrders(2, /*with_predicate=*/false);
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(JoinTest, AnEmptyRightTableReturnsNoTuples) {
    createUsersTable();
    seedUsers(5);
    createTable("orders", "table_orders", ordersSchema());

    auto plan     = usersJoinOrders(2, /*with_predicate=*/false);
    auto executor = build(*plan);
    EXPECT_TRUE(collectAll(*executor).empty());
}

TEST_F(JoinTest, InitRewindsTheJoin) {
    createUsersTable();
    seedUsers(5);
    createAndSeedOrders();

    auto plan     = usersJoinOrders(2);
    auto executor = build(*plan);
    auto first    = collectAll(*executor);
    auto second   = collectAll(*executor);

    EXPECT_EQ(first.size(), 3u);
    EXPECT_EQ(pairsOf(first), pairsOf(second));
}

TEST_F(JoinTest, NextBeforeInitFails) {
    createUsersTable();
    createAndSeedOrders();

    auto  plan     = usersJoinOrders(2);
    auto  executor = build(*plan);
    Tuple tuple;
    auto  result = executor->next(&tuple);

    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ExecutorNotInitialized);
}

TEST_F(JoinTest, ExhaustedJoinKeepsReturningFalse) {
    createUsersTable();
    seedUsers(2);
    createAndSeedOrders();

    auto plan     = usersJoinOrders(1);
    auto executor = build(*plan);
    collectAll(*executor);

    Tuple tuple;
    for (int i = 0; i < 3; ++i) {
        auto result = executor->next(&tuple);
        ASSERT_TRUE(result.isOk()) << result.error().message;
        EXPECT_FALSE(result.value());
    }
}

TEST_F(JoinTest, ClashingColumnNamesAreRejected) {
    createUsersTable();
    createTable("users_archive", "table_users_archive", usersSchema());

    auto result = NestedLoopJoinPlanNode::create(scanOf("users"), scanOf("users_archive"),
                                                 nullptr);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST_F(JoinTest, NullChildrenAreRejected) {
    createUsersTable();

    auto result = NestedLoopJoinPlanNode::create(scanOf("users"), nullptr, nullptr);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(JoinTest, AZeroBlockSizeIsRejected) {
    createUsersTable();
    createAndSeedOrders();

    auto result = NestedLoopJoinPlanNode::create(scanOf("users"), scanOf("orders"), nullptr, 0);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST_F(JoinTest, ANonBooleanPredicateIsRejected) {
    createUsersTable();
    createAndSeedOrders();

    auto result = NestedLoopJoinPlanNode::create(scanOf("users"), scanOf("orders"),
                                                 lit(Value{int32_t{1}}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST_F(JoinTest, AMistypedPredicateFailsAtRunTime) {
    createUsersTable();
    seedUsers(2);
    createAndSeedOrders();

    auto left   = scanOf("users");
    auto right  = scanOf("orders");
    auto joined = NestedLoopJoinPlanNode::joinSchema(left->outputSchema(), right->outputSchema());
    ASSERT_TRUE(joined.isOk());
    const Schema schema = joined.take();

    // name (VARCHAR) = user_id (INT32) is only detectable per row.
    auto plan = NestedLoopJoinPlanNode::create(
        std::move(left), std::move(right),
        cmp(ComparisonType::EQ, col(schema, "name"), col(schema, "user_id")));
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto executor = build(*plan.value());

    EXPECT_EQ(drainUntilError(*executor).code, Error::Code::TypeMismatch);
}

TEST_F(JoinTest, DeleteAboveAJoinIsRejected) {
    createUsersTable();
    createAndSeedOrders();

    auto result = DeletePlanNode::create(usersRef(), usersJoinOrders(2));
    ASSERT_TRUE(result.isErr());
}

TEST_F(JoinTest, JoinFilterProjectComposes) {
    // SELECT name, amount FROM users JOIN orders ON id = user_id WHERE amount > 5.0
    createUsersTable();
    seedUsers(5);
    createAndSeedOrders();

    auto join = usersJoinOrders(2);
    const Schema schema = join->outputSchema();

    auto filter = filterOf(std::move(join),
                           cmp(ComparisonType::GT, col(schema, "amount"), lit(Value{5.0})));
    auto plan = projectOf(std::move(filter),
                          exprs(col(schema, "name"), col(schema, "amount")),
                          {"name", "amount"});

    ExecutionEngine engine(ctx_.get());
    auto            result = engine.execute(plan.get());
    ASSERT_TRUE(result.isOk()) << result.error().message;

    auto rows = result.take();
    ASSERT_EQ(rows.size(), 2u); // orders 11 (10.0) and 12 (15.0)
    double total = 0;
    for (const auto& row : rows) {
        total += std::get<double>(row.get(1));
    }
    EXPECT_DOUBLE_EQ(total, 25.0);
}

TEST_F(JoinTest, SelfJoinWorksThroughAliasingProjections) {
    // users a JOIN users b ON a.id = b.id, with b's columns renamed.
    createUsersTable();
    seedUsers(3);

    const Schema schema = usersSchema();
    auto         right  = projectOf(scanOf("users"),
                                    exprs(col(schema, "id"), col(schema, "name")),
                                    {"other_id", "other_name"});
    auto         left   = projectOf(scanOf("users"),
                                    exprs(col(schema, "id"), col(schema, "name")),
                                    {"id", "name"});

    auto joined = NestedLoopJoinPlanNode::joinSchema(left->outputSchema(), right->outputSchema());
    ASSERT_TRUE(joined.isOk()) << joined.error().message;
    const Schema joined_schema = joined.take();

    auto plan = NestedLoopJoinPlanNode::create(
        std::move(left), std::move(right),
        cmp(ComparisonType::LT, col(joined_schema, "id"), col(joined_schema, "other_id")), 2);
    ASSERT_TRUE(plan.isOk()) << plan.error().message;
    auto executor = build(*plan.value());

    EXPECT_EQ(collectAll(*executor).size(), 3u); // (0,1) (0,2) (1,2)
}

// ─── CreateTable ─────────────────────────────────────────────────────────────

class CreateTableTest : public ExecutorTest {
protected:
    static std::vector<Column> codeColumns() {
        return {Column{"id", ColumnType::INT32, 0}, Column{"code", ColumnType::CHAR, 8}};
    }

    storage::Result<std::vector<Row>> runCreate(const std::string& name) {
        auto plan = CreateTablePlanNode::create(name, codeColumns());
        EXPECT_TRUE(plan.isOk()) << plan.error().message;
        ExecutionEngine engine(ctx_.get());
        return engine.execute(plan.value().get());
    }
};

TEST_F(CreateTableTest, CreatesAndRegistersTheTable) {
    auto result = runCreate("codes");
    ASSERT_TRUE(result.isOk()) << result.error().message;
    ASSERT_EQ(result.value().size(), 1u);
    EXPECT_EQ(std::get<int64_t>(result.value()[0].get(0)), 0);

    auto tables = catalog_->listTables();
    ASSERT_TRUE(tables.isOk());
    ASSERT_EQ(tables.value().size(), 1u);
    EXPECT_EQ(tables.value()[0], "codes");

    auto info = catalog_->getTableInfo("codes");
    ASSERT_TRUE(info.isOk());
    EXPECT_EQ(info.value().file_name, "table_codes");
    EXPECT_EQ(info.value().columns.size(), 2u);
}

TEST_F(CreateTableTest, NewTableIsEmptyAndWritable) {
    ASSERT_TRUE(runCreate("codes").isOk());
    EXPECT_EQ(liveRowCount("codes"), 0u);

    std::vector<Row> rows;
    rows.emplace_back(std::vector<Value>{int32_t{1}, std::string("abc")});
    rows.emplace_back(std::vector<Value>{int32_t{2}, std::string("def")});
    auto insert = InsertPlanNode::create(tableRef("codes"), std::move(rows));
    ASSERT_TRUE(insert.isOk()) << insert.error().message;
    EXPECT_EQ(runDml(*insert.value()), 2);

    EXPECT_EQ(liveRowCount("codes"), 2u);
}

TEST_F(CreateTableTest, DuplicateNameFailsAndLeavesTheCatalogAlone) {
    ASSERT_TRUE(runCreate("codes").isOk());
    auto again = runCreate("codes");
    ASSERT_TRUE(again.isErr());
    EXPECT_EQ(again.error().code, Error::Code::DuplicateTable);

    auto tables = catalog_->listTables();
    ASSERT_TRUE(tables.isOk());
    EXPECT_EQ(tables.value().size(), 1u);
}

TEST_F(CreateTableTest, InvalidSchemaIsRejectedAtPlanTime) {
    auto plan = CreateTablePlanNode::create(
        "dup", {Column{"a", ColumnType::INT32, 0}, Column{"a", ColumnType::INT64, 0}});
    ASSERT_TRUE(plan.isErr());
    EXPECT_EQ(plan.error().code, Error::Code::SchemaInvalid);

    auto empty = CreateTablePlanNode::create("none", {});
    ASSERT_TRUE(empty.isErr());
    EXPECT_EQ(empty.error().code, Error::Code::SchemaInvalid);
}

TEST_F(CreateTableTest, UnsafeTableNamesAreRejectedAtPlanTime) {
    for (const char* bad : {"", "a b", "../x", "x/y", "naïve", "x.y"}) {
        auto plan = CreateTablePlanNode::create(bad, codeColumns());
        ASSERT_TRUE(plan.isErr()) << "'" << bad << "'";
        EXPECT_EQ(plan.error().code, Error::Code::PlanInvalid);
    }
    auto too_long = CreateTablePlanNode::create(std::string(MAX_TABLE_NAME_LENGTH + 1, 'a'),
                                                codeColumns());
    ASSERT_TRUE(too_long.isErr());
    EXPECT_EQ(too_long.error().code, Error::Code::PlanInvalid);

    // The longest legal name must actually fit the page directory's file registry.
    auto longest = runCreate(std::string(MAX_TABLE_NAME_LENGTH, 'a'));
    EXPECT_TRUE(longest.isOk()) << longest.error().message;
}

TEST_F(CreateTableTest, TableSurvivesARestart) {
    ASSERT_TRUE(runCreate("codes").isOk());
    std::vector<Row> rows;
    rows.emplace_back(std::vector<Value>{int32_t{7}, std::string("xyz")});
    auto insert = InsertPlanNode::create(tableRef("codes"), std::move(rows));
    ASSERT_TRUE(insert.isOk());
    EXPECT_EQ(runDml(*insert.value()), 1);

    recycleBufferPool();

    EXPECT_EQ(liveRowCount("codes"), 1u);
}

TEST_F(CreateTableTest, NextBeforeInitFails) {
    auto plan = CreateTablePlanNode::create("codes", codeColumns());
    ASSERT_TRUE(plan.isOk());
    auto executor = build(*plan.value());
    Tuple tuple;
    auto  result = executor->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ExecutorNotInitialized);
}
