// tests/execution/group_by_test.cpp
//
// GroupByPlanNode / GroupByExecutor: sort-based aggregation on top of the external
// merge sort.
#include <gtest/gtest.h>
#include "access_method/heap/table_heap.h"
#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "execution/execution_context.h"
#include "execution/execution_engine.h"
#include "execution/executor_factory.h"
#include "execution/expressions/arithmetic_expression.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/group_by_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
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

// Table "t": id INT32 (unique, scrambled), grp INT32 (id % 5), name VARCHAR(16),
// score DOUBLE (id / 2).
constexpr int ROWS = 100;
} // namespace

class GroupByTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_group_by_tests";
        temp_dir_ = test_dir_ / "tmp";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);

        dm_ = std::make_unique<DiskManager>();
        auto directory_result = ArrayPageDirectory::open(*dm_, test_dir_);
        ASSERT_TRUE(directory_result.isOk()) << directory_result.error().message;
        directory_ = directory_result.take();
        bpm_       = std::make_unique<BufferPoolManager>(16, *dm_, *directory_, NO_FLUSHER);

        auto catalog_result = SystemCatalog::bootstrap(*bpm_, *directory_);
        ASSERT_TRUE(catalog_result.isOk()) << catalog_result.error().message;
        catalog_ = std::make_unique<SystemCatalog>(catalog_result.take());
        ctx_     = std::make_unique<ExecutionContext>(*bpm_, *catalog_, temp_dir_);

        auto schema = Schema::create({
            Column{"id",    ColumnType::INT32,   0},
            Column{"grp",   ColumnType::INT32,   0},
            Column{"name",  ColumnType::VARCHAR, 16},
            Column{"score", ColumnType::DOUBLE,  0},
        });
        ASSERT_TRUE(schema.isOk());
        auto heap_result = TableHeap::create(*bpm_, schema.value(), "table_t");
        ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap heap = heap_result.take();
        ASSERT_TRUE(catalog_->registerTable("t", "table_t", heap.tableId(), schema.value()).isOk());
    }

    void TearDown() override {
        ctx_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        dm_.reset();
        fs::remove_all(test_dir_);
    }

    void seed(int n) {
        auto heap_result = ctx_->tableHeap(tableRef());
        ASSERT_TRUE(heap_result.isOk());
        TableHeap* heap = heap_result.take();
        for (int i = 0; i < n; ++i) {
            const int id = (i * 37 + 11) % n;
            Row row(std::vector<Value>{int32_t{id}, int32_t{id % 5},
                                       "n" + std::to_string(id), static_cast<double>(id) / 2.0});
            ASSERT_TRUE(heap->insertRow(row).isOk());
        }
    }

    TableRef tableRef() {
        auto result = resolveTable(*catalog_, "t");
        EXPECT_TRUE(result.isOk());
        return result.take();
    }

    static AbstractExpression::Ref col(const Schema& schema, const std::string& name) {
        auto result = ColumnValueExpression::create(schema, name);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    static AbstractExpression::Ref lit(Value v) { return ConstantExpression::create(std::move(v)); }

    AbstractPlanNode::Ref scan() {
        auto result = SeqScanPlanNode::create(*catalog_, "t");
        EXPECT_TRUE(result.isOk());
        return result.take();
    }

    // Aggregate over `column` (empty for COUNT(*)).
    static AggregateSpec agg(AggregateKind kind, const Schema& schema, const std::string& column,
                             const std::string& name) {
        AggregateSpec spec;
        spec.kind = kind;
        if (!column.empty()) {
            spec.argument = col(schema, column);
        }
        spec.name = name;
        return spec;
    }

    static std::vector<GroupKey> keysOf(const Schema& schema, const std::vector<std::string>& names) {
        std::vector<GroupKey> keys;
        for (const std::string& name : names) {
            keys.push_back(GroupKey{col(schema, name), name});
        }
        return keys;
    }

    std::size_t tempFileCount() const {
        if (!fs::exists(temp_dir_)) {
            return 0;
        }
        std::size_t n = 0;
        for (const auto& entry : fs::directory_iterator(temp_dir_)) {
            (void)entry;
            ++n;
        }
        return n;
    }

    static std::vector<Tuple> drain(AbstractExecutor& executor) {
        std::vector<Tuple> tuples;
        EXPECT_TRUE(executor.init().isOk());
        Tuple tuple;
        for (;;) {
            auto has_tuple = executor.next(&tuple);
            EXPECT_TRUE(has_tuple.isOk()) << has_tuple.error().message;
            if (has_tuple.isErr() || !has_tuple.value()) {
                break;
            }
            tuples.push_back(tuple);
        }
        return tuples;
    }

    // grp, COUNT(*), SUM(id), MIN(id), MAX(id), AVG(score), SUM(score) over the whole table.
    AbstractPlanNode::Ref byGrp(std::size_t run_size = 1024, std::size_t fan_in = 8) {
        auto child        = scan();
        const Schema& s   = child->outputSchema();
        std::vector<AggregateSpec> aggs;
        aggs.push_back(agg(AggregateKind::CountStar, s, "", "cnt"));
        aggs.push_back(agg(AggregateKind::Sum, s, "id", "sum_id"));
        aggs.push_back(agg(AggregateKind::Min, s, "id", "min_id"));
        aggs.push_back(agg(AggregateKind::Max, s, "id", "max_id"));
        aggs.push_back(agg(AggregateKind::Avg, s, "score", "avg_score"));
        aggs.push_back(agg(AggregateKind::Sum, s, "score", "sum_score"));
        auto keys   = keysOf(s, {"grp"});
        auto result = GroupByPlanNode::create(std::move(child), std::move(keys), std::move(aggs),
                                              run_size, fan_in);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    void checkByGrp(const std::vector<Tuple>& rows) {
        ASSERT_EQ(rows.size(), 5u);
        for (int g = 0; g < 5; ++g) {
            const Row& r = rows[g].row;
            ASSERT_EQ(r.values().size(), 7u);
            EXPECT_EQ(std::get<int32_t>(r.get(0)), g);
            EXPECT_EQ(std::get<int64_t>(r.get(1)), 20);
            EXPECT_EQ(std::get<int64_t>(r.get(2)), 20 * g + 950);
            EXPECT_EQ(std::get<int32_t>(r.get(3)), g);
            EXPECT_EQ(std::get<int32_t>(r.get(4)), g + 95);
            EXPECT_DOUBLE_EQ(std::get<double>(r.get(5)), (20.0 * g + 950.0) / 40.0);
            EXPECT_DOUBLE_EQ(std::get<double>(r.get(6)), (20.0 * g + 950.0) / 2.0);
            EXPECT_FALSE(rows[g].rid.page_id != RID{}.page_id);
        }
    }

    fs::path                            test_dir_;
    fs::path                            temp_dir_;
    std::unique_ptr<DiskManager>        dm_;
    std::unique_ptr<ArrayPageDirectory> directory_;
    std::unique_ptr<BufferPoolManager>  bpm_;
    std::unique_ptr<SystemCatalog>      catalog_;
    std::unique_ptr<ExecutionContext>   ctx_;
};

// ─── Plan node ───────────────────────────────────────────────────────────────

TEST_F(GroupByTest, OutputSchemaIsKeysThenAggregatesWithDerivedTypes) {
    auto plan = byGrp();
    EXPECT_EQ(plan->type(), PlanNodeType::GroupBy);
    const auto& cols = plan->outputSchema().columns();
    ASSERT_EQ(cols.size(), 7u);
    EXPECT_EQ(cols[0].name, "grp");
    EXPECT_EQ(cols[0].type, ColumnType::INT32);
    EXPECT_EQ(cols[1].type, ColumnType::INT64);  // COUNT
    EXPECT_EQ(cols[2].type, ColumnType::INT64);  // SUM(int)
    EXPECT_EQ(cols[3].type, ColumnType::INT32);  // MIN(int32)
    EXPECT_EQ(cols[4].type, ColumnType::INT32);  // MAX(int32)
    EXPECT_EQ(cols[5].type, ColumnType::DOUBLE); // AVG
    EXPECT_EQ(cols[6].type, ColumnType::DOUBLE); // SUM(double)
}

TEST_F(GroupByTest, KeyedGroupByWrapsItsChildInASort) {
    auto plan = byGrp();
    ASSERT_EQ(plan->childCount(), 1u);
    EXPECT_EQ(plan->childAt(0)->type(), PlanNodeType::Sort);
    EXPECT_EQ(plan->childAt(0)->childAt(0)->type(), PlanNodeType::SeqScan);
}

TEST_F(GroupByTest, GlobalAggregateHasNoSort) {
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, child->outputSchema(), "", "cnt"));
    auto plan = GroupByPlanNode::create(std::move(child), {}, std::move(aggs));
    ASSERT_TRUE(plan.isOk());
    EXPECT_EQ(plan.value()->childAt(0)->type(), PlanNodeType::SeqScan);
}

TEST_F(GroupByTest, MinMaxKeepTheArgumentsTypeAndLength) {
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::Min, child->outputSchema(), "name", "lo"));
    auto plan = GroupByPlanNode::create(std::move(child), {}, std::move(aggs));
    ASSERT_TRUE(plan.isOk());
    EXPECT_EQ(plan.value()->outputSchema().columns()[0].type, ColumnType::VARCHAR);
    EXPECT_EQ(plan.value()->outputSchema().columns()[0].length, 16u);
}

TEST_F(GroupByTest, PlanNodeRejectsBadArguments) {
    auto make_aggs = [&](AggregateKind kind, const std::string& column) {
        std::vector<AggregateSpec> aggs;
        aggs.push_back(agg(kind, scan()->outputSchema(), column, "a"));
        return aggs;
    };

    EXPECT_EQ(GroupByPlanNode::create(nullptr, {}, make_aggs(AggregateKind::CountStar, "")).error().code,
              Error::Code::PlanInvalid);
    EXPECT_EQ(GroupByPlanNode::create(scan(), {}, {}).error().code, Error::Code::PlanInvalid);

    std::vector<GroupKey> null_key;
    null_key.push_back(GroupKey{nullptr, "k"});
    EXPECT_EQ(GroupByPlanNode::create(scan(), std::move(null_key), {}).error().code,
              Error::Code::PlanInvalid);

    // An argument is missing / unexpected.
    EXPECT_EQ(GroupByPlanNode::create(scan(), {}, make_aggs(AggregateKind::Sum, "")).error().code,
              Error::Code::PlanInvalid);
    EXPECT_EQ(GroupByPlanNode::create(scan(), {}, make_aggs(AggregateKind::CountStar, "id")).error().code,
              Error::Code::PlanInvalid);

    // SUM / AVG of a string.
    EXPECT_EQ(GroupByPlanNode::create(scan(), {}, make_aggs(AggregateKind::Sum, "name")).error().code,
              Error::Code::TypeMismatch);
    EXPECT_EQ(GroupByPlanNode::create(scan(), {}, make_aggs(AggregateKind::Avg, "name")).error().code,
              Error::Code::TypeMismatch);

    auto keys = [&] { return keysOf(scan()->outputSchema(), {"grp"}); };
    EXPECT_EQ(GroupByPlanNode::create(scan(), keys(), {}, 0, 8).error().code, Error::Code::PlanInvalid);
    EXPECT_EQ(GroupByPlanNode::create(scan(), keys(), {}, 8, 1).error().code, Error::Code::PlanInvalid);
}

TEST_F(GroupByTest, DuplicateOutputNamesAreRejected) {
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, child->outputSchema(), "", "grp"));
    auto keys = keysOf(child->outputSchema(), {"grp"});
    EXPECT_EQ(GroupByPlanNode::create(std::move(child), std::move(keys), std::move(aggs)).error().code,
              Error::Code::SchemaInvalid);
}

// ─── Execution ───────────────────────────────────────────────────────────────

TEST_F(GroupByTest, GroupsAndAggregatesInOneRun) {
    seed(ROWS);
    auto plan = byGrp();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    checkByGrp(drain(*exec));
}

TEST_F(GroupByTest, SpillsThroughManyRunsAndMergePasses) {
    seed(ROWS);
    auto plan = byGrp(3, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    checkByGrp(drain(*exec));
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(GroupByTest, RewindsOnInit) {
    seed(ROWS);
    auto plan = byGrp(7, 3);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    checkByGrp(drain(*exec));
    checkByGrp(drain(*exec));
}

TEST_F(GroupByTest, KeepsReturningFalseOnceExhausted) {
    seed(ROWS);
    auto plan = byGrp();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    drain(*exec);
    Tuple tuple;
    EXPECT_FALSE(exec->next(&tuple).value());
    EXPECT_FALSE(exec->next(&tuple).value());
}

TEST_F(GroupByTest, NextBeforeInitFails) {
    auto plan = byGrp();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    Tuple tuple;
    EXPECT_EQ(exec->next(&tuple).error().code, Error::Code::ExecutorNotInitialized);
}

TEST_F(GroupByTest, EveryRowItsOwnGroup) {
    seed(ROWS);
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, child->outputSchema(), "", "cnt"));
    auto keys = keysOf(child->outputSchema(), {"id"});
    auto plan = GroupByPlanNode::create(std::move(child), std::move(keys), std::move(aggs), 8, 3).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), static_cast<std::size_t>(ROWS));
    for (int i = 0; i < ROWS; ++i) {
        EXPECT_EQ(std::get<int32_t>(rows[i].row.get(0)), i);
        EXPECT_EQ(std::get<int64_t>(rows[i].row.get(1)), 1);
    }
}

TEST_F(GroupByTest, MultipleKeys) {
    seed(ROWS);
    // (grp, id % 2): 10 groups of 10, ascending by grp then parity.
    auto child = scan();
    const Schema& s = child->outputSchema();
    std::vector<GroupKey> keys = keysOf(s, {"grp"});
    keys.push_back(GroupKey{
        ArithmeticExpression::create(ArithmeticType::DIV, col(s, "id"), lit(Value{int32_t{50}})).take(),
        "half"});
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, s, "", "cnt"));
    auto plan = GroupByPlanNode::create(std::move(child), std::move(keys), std::move(aggs), 4, 3).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 10u);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        EXPECT_EQ(std::get<int32_t>(rows[i].row.get(0)), static_cast<int32_t>(i / 2));
        EXPECT_EQ(std::get<int32_t>(rows[i].row.get(1)), static_cast<int32_t>(i % 2));
        EXPECT_EQ(std::get<int64_t>(rows[i].row.get(2)), 10);
    }
}

TEST_F(GroupByTest, KeyIsAnExpression) {
    seed(ROWS);
    auto child = scan();
    const Schema& s = child->outputSchema();
    std::vector<GroupKey> keys;
    keys.push_back(GroupKey{
        ArithmeticExpression::create(ArithmeticType::DIV, col(s, "id"), lit(Value{int32_t{10}})).take(),
        "decade"});
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::Sum, s, "id", "total"));
    auto plan = GroupByPlanNode::create(std::move(child), std::move(keys), std::move(aggs)).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 10u);
    for (int d = 0; d < 10; ++d) {
        EXPECT_EQ(std::get<int32_t>(rows[d].row.get(0)), d);
        EXPECT_EQ(std::get<int64_t>(rows[d].row.get(1)), 10 * (10 * d) + 45);
    }
}

TEST_F(GroupByTest, MinMaxOverStringsAndGroupByString) {
    seed(ROWS);
    auto child = scan();
    const Schema& s = child->outputSchema();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::Min, s, "name", "lo"));
    aggs.push_back(agg(AggregateKind::Max, s, "name", "hi"));
    aggs.push_back(agg(AggregateKind::Count, s, "name", "cnt"));
    auto plan = GroupByPlanNode::create(std::move(child), keysOf(s, {"grp"}), std::move(aggs), 5, 2).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 5u);
    for (int g = 0; g < 5; ++g) {
        std::vector<std::string> names;
        for (int id = g; id < ROWS; id += 5) {
            names.push_back("n" + std::to_string(id));
        }
        EXPECT_EQ(std::get<std::string>(rows[g].row.get(1)), *std::min_element(names.begin(), names.end()));
        EXPECT_EQ(std::get<std::string>(rows[g].row.get(2)), *std::max_element(names.begin(), names.end()));
        EXPECT_EQ(std::get<int64_t>(rows[g].row.get(3)), 20);
    }

    // And grouping BY the string column: every name is distinct.
    auto child2 = scan();
    std::vector<AggregateSpec> aggs2;
    aggs2.push_back(agg(AggregateKind::CountStar, child2->outputSchema(), "", "cnt"));
    auto keys2  = keysOf(child2->outputSchema(), {"name"});
    auto plan2  = GroupByPlanNode::create(std::move(child2), std::move(keys2), std::move(aggs2)).take();
    auto exec2  = buildExecutor(ctx_.get(), plan2.get()).take();
    EXPECT_EQ(drain(*exec2).size(), static_cast<std::size_t>(ROWS));
}

TEST_F(GroupByTest, KeysOnlyBehavesLikeDistinct) {
    seed(ROWS);
    auto child = scan();
    auto keys  = keysOf(child->outputSchema(), {"grp"});
    auto plan  = GroupByPlanNode::create(std::move(child), std::move(keys), {}).take();
    auto exec  = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows  = drain(*exec);
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_EQ(rows[0].row.values().size(), 1u);
}

TEST_F(GroupByTest, GlobalAggregate) {
    seed(ROWS);
    auto child = scan();
    const Schema& s = child->outputSchema();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, s, "", "cnt"));
    aggs.push_back(agg(AggregateKind::Sum, s, "id", "total"));
    aggs.push_back(agg(AggregateKind::Max, s, "score", "top"));
    auto plan = GroupByPlanNode::create(std::move(child), {}, std::move(aggs)).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(std::get<int64_t>(rows[0].row.get(0)), ROWS);
    EXPECT_EQ(std::get<int64_t>(rows[0].row.get(1)), ROWS * (ROWS - 1) / 2);
    EXPECT_DOUBLE_EQ(std::get<double>(rows[0].row.get(2)), (ROWS - 1) / 2.0);
}

TEST_F(GroupByTest, EmptyInputWithKeysProducesNoGroups) {
    auto plan = byGrp();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_TRUE(drain(*exec).empty());
}

TEST_F(GroupByTest, EmptyInputGlobalCountIsZero) {
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, child->outputSchema(), "", "cnt"));
    aggs.push_back(agg(AggregateKind::Count, child->outputSchema(), "id", "cnt_id"));
    auto plan = GroupByPlanNode::create(std::move(child), {}, std::move(aggs)).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(std::get<int64_t>(rows[0].row.get(0)), 0);
    EXPECT_EQ(std::get<int64_t>(rows[0].row.get(1)), 0);
}

TEST_F(GroupByTest, EmptyInputGlobalSumHasNoValue) {
    auto child = scan();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::Sum, child->outputSchema(), "id", "total"));
    auto plan = GroupByPlanNode::create(std::move(child), {}, std::move(aggs)).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    ASSERT_TRUE(exec->init().isOk());
    Tuple tuple;
    auto  result = exec->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST_F(GroupByTest, SumOverflowIsAnError) {
    auto heap_result = ctx_->tableHeap(tableRef());
    ASSERT_TRUE(heap_result.isOk());
    TableHeap* heap = heap_result.take();

    auto schema = Schema::create({Column{"v", ColumnType::INT64, 0}});
    auto big    = TableHeap::create(*bpm_, schema.value(), "table_big");
    ASSERT_TRUE(big.isOk());
    TableHeap big_heap = big.take();
    ASSERT_TRUE(catalog_->registerTable("big", "table_big", big_heap.tableId(), schema.value()).isOk());
    auto big_ref = resolveTable(*catalog_, "big").take();
    auto heap_ptr = ctx_->tableHeap(big_ref).take();
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(heap_ptr->insertRow(Row(std::vector<Value>{std::numeric_limits<int64_t>::max()})).isOk());
    }
    (void)heap;

    auto scan_big = SeqScanPlanNode::create(*catalog_, "big").take();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::Sum, scan_big->outputSchema(), "v", "total"));
    auto plan = GroupByPlanNode::create(std::move(scan_big), {}, std::move(aggs)).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    ASSERT_TRUE(exec->init().isOk());
    Tuple tuple;
    auto  result = exec->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST_F(GroupByTest, ASortErrorSurfacesAndLeavesNoTempFiles) {
    seed(ROWS);
    // Comparing a string key with... a bad key expression: grp + 'x' fails at plan time, so
    // instead break the child: a filter comparing an INT32 column with a string errors per row.
    auto child = scan();
    const Schema& s = child->outputSchema();
    auto bad = ComparisonExpression::create(ComparisonType::EQ, col(s, "id"),
                                            lit(Value{std::string("x")})).take();
    auto filtered = FilterPlanNode::create(std::move(child), std::move(bad)).take();
    std::vector<AggregateSpec> aggs;
    aggs.push_back(agg(AggregateKind::CountStar, filtered->outputSchema(), "", "cnt"));
    auto keys = keysOf(filtered->outputSchema(), {"grp"});
    auto plan = GroupByPlanNode::create(std::move(filtered), std::move(keys), std::move(aggs), 4, 2).take();
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    ASSERT_TRUE(exec->init().isOk());
    Tuple tuple;
    EXPECT_TRUE(exec->next(&tuple).isErr());
    exec.reset();
    EXPECT_EQ(tempFileCount(), 0u);
}

// ─── Composition ─────────────────────────────────────────────────────────────

TEST_F(GroupByTest, HavingIsAFilterOverTheGroupBy) {
    seed(ROWS);
    auto plan  = byGrp();
    const Schema& s = plan->outputSchema();
    auto having = ComparisonExpression::create(ComparisonType::GE, col(s, "grp"), lit(Value{int32_t{3}})).take();
    auto filtered = FilterPlanNode::create(std::move(plan), std::move(having)).take();
    auto exec = buildExecutor(ctx_.get(), filtered.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(std::get<int32_t>(rows[0].row.get(0)), 3);
    EXPECT_EQ(std::get<int32_t>(rows[1].row.get(0)), 4);
}

TEST_F(GroupByTest, ProjectsOverTheGroupBy) {
    seed(ROWS);
    auto plan = byGrp();
    const Schema& s = plan->outputSchema();
    std::vector<AbstractExpression::Ref> exprs;
    exprs.push_back(col(s, "cnt"));
    exprs.push_back(col(s, "grp"));
    auto projected = ProjectPlanNode::create(std::move(plan), std::move(exprs), {"n", "g"}).take();
    ExecutionEngine engine(ctx_.get());
    auto rows = engine.execute(projected.get());
    ASSERT_TRUE(rows.isOk()) << rows.error().message;
    ASSERT_EQ(rows.value().size(), 5u);
    EXPECT_EQ(std::get<int64_t>(rows.value()[2].get(0)), 20);
    EXPECT_EQ(std::get<int32_t>(rows.value()[2].get(1)), 2);
}

TEST_F(GroupByTest, ExpressionCloneIsIndependent) {
    auto child = scan();
    const Schema& s = child->outputSchema();
    auto original = ArithmeticExpression::create(ArithmeticType::ADD, col(s, "id"), lit(Value{int32_t{1}})).take();
    auto copy     = original->clone();
    original.reset();
    Row row(std::vector<Value>{int32_t{4}, int32_t{0}, std::string("a"), 0.0});
    auto value = copy->evaluate(row, s);
    ASSERT_TRUE(value.isOk());
    EXPECT_EQ(std::get<int32_t>(value.value()), 5);
}
