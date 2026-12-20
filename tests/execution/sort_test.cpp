// tests/execution/sort_test.cpp
//
// SortPlanNode / SortExecutor: the external merge sort and its spill-file lifecycle.
#include <gtest/gtest.h>
#include "access_method/heap/table_heap.h"
#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "execution/execution_context.h"
#include "execution/execution_engine.h"
#include "execution/executor_factory.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "execution/plans/sort_plan_node.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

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

// Table "t": id INT32 (unique, scrambled), grp INT32 (id % 5), name VARCHAR(16), score DOUBLE.
constexpr int ROWS = 100;
} // namespace

class SortTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_sort_tests";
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

    // Inserts n rows with ids 0..n-1 in a scrambled (but deterministic) order.
    void seed(int n) {
        auto heap_result = ctx_->tableHeap(tableRef());
        ASSERT_TRUE(heap_result.isOk());
        TableHeap* heap = heap_result.take();
        for (int i = 0; i < n; ++i) {
            const int id = (i * 37 + 11) % n; // 37 is coprime with 100 and 50 and 7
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

    AbstractPlanNode::Ref scan() {
        auto result = SeqScanPlanNode::create(*catalog_, "t");
        EXPECT_TRUE(result.isOk());
        return result.take();
    }

    // Sort over `child` by the named columns; a leading '-' means descending.
    static AbstractPlanNode::Ref sortOf(AbstractPlanNode::Ref child,
                                        const std::vector<std::string>& by,
                                        std::size_t run_size = 1024, std::size_t fan_in = 8) {
        std::vector<SortKey> keys;
        for (const std::string& name : by) {
            const bool desc = name[0] == '-';
            keys.push_back(SortKey{col(child->outputSchema(), desc ? name.substr(1) : name), !desc});
        }
        auto result = SortPlanNode::create(std::move(child), std::move(keys), run_size, fan_in);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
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

    static std::vector<int32_t> ids(const std::vector<Tuple>& tuples) {
        std::vector<int32_t> out;
        for (const Tuple& t : tuples) {
            out.push_back(std::get<int32_t>(t.row.get(0)));
        }
        return out;
    }

    static std::vector<int32_t> iota(int from, int to) {
        std::vector<int32_t> v;
        for (int i = from; i < to; ++i) v.push_back(i);
        return v;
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

TEST_F(SortTest, PlanNodeInheritsTheChildSchema) {
    auto plan = sortOf(scan(), {"id"});
    EXPECT_EQ(plan->type(), PlanNodeType::Sort);
    EXPECT_EQ(plan->outputSchema().columnCount(), 4u);
    EXPECT_EQ(plan->childCount(), 1u);
}

TEST_F(SortTest, PlanNodeRejectsBadArguments) {
    auto child = scan();
    EXPECT_EQ(SortPlanNode::create(nullptr, {}).error().code, Error::Code::PlanInvalid);
    EXPECT_EQ(SortPlanNode::create(scan(), {}).error().code, Error::Code::PlanInvalid);

    std::vector<SortKey> null_key;
    null_key.push_back(SortKey{nullptr, true});
    EXPECT_EQ(SortPlanNode::create(scan(), std::move(null_key)).error().code,
              Error::Code::PlanInvalid);

    auto make_keys = [&] {
        std::vector<SortKey> keys;
        keys.push_back(SortKey{col(child->outputSchema(), "id"), true});
        return keys;
    };
    EXPECT_EQ(SortPlanNode::create(scan(), make_keys(), 0, 8).error().code,
              Error::Code::PlanInvalid);
    EXPECT_EQ(SortPlanNode::create(scan(), make_keys(), 8, 1).error().code,
              Error::Code::PlanInvalid);
}

// ─── Ordering ────────────────────────────────────────────────────────────────

TEST_F(SortTest, SortsAscendingInOneRun) {
    seed(ROWS);
    auto plan = sortOf(scan(), {"id"});
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_EQ(ids(drain(*exec)), iota(0, ROWS));
}

TEST_F(SortTest, SortsDescending) {
    seed(ROWS);
    auto plan = sortOf(scan(), {"-id"});
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto expected = iota(0, ROWS);
    std::reverse(expected.begin(), expected.end());
    EXPECT_EQ(ids(drain(*exec)), expected);
}

TEST_F(SortTest, ManyRunsAndSeveralMergePasses) {
    seed(ROWS);
    // 100 tuples / run of 3 = 34 runs; fan-in 2 forces 6 merge passes; output batches of 3.
    auto plan = sortOf(scan(), {"id"}, 3, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_EQ(ids(drain(*exec)), iota(0, ROWS));
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, FanInThatDoesNotDivideTheRunCount) {
    seed(ROWS);
    auto plan = sortOf(scan(), {"-id"}, 7, 3); // 15 runs
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto expected = iota(0, ROWS);
    std::reverse(expected.begin(), expected.end());
    EXPECT_EQ(ids(drain(*exec)), expected);
}

TEST_F(SortTest, MultiKeyOrdering) {
    seed(ROWS);
    auto plan = sortOf(scan(), {"grp", "-id"}, 4, 3);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), static_cast<std::size_t>(ROWS));
    for (std::size_t i = 1; i < rows.size(); ++i) {
        const int32_t g0 = std::get<int32_t>(rows[i - 1].row.get(1));
        const int32_t g1 = std::get<int32_t>(rows[i].row.get(1));
        ASSERT_LE(g0, g1);
        if (g0 == g1) {
            EXPECT_GT(std::get<int32_t>(rows[i - 1].row.get(0)),
                      std::get<int32_t>(rows[i].row.get(0)));
        }
    }
}

TEST_F(SortTest, SortIsStableAcrossRunsAndMerges) {
    seed(ROWS);
    // Sort by grp only. Within a group, rows must stay in table (scan) order.
    auto scan_plan = scan();
    auto scan_exec = buildExecutor(ctx_.get(), scan_plan.get()).take();
    auto scanned   = ids(drain(*scan_exec));

    auto plan = sortOf(scan(), {"grp"}, 6, 3);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto sorted = ids(drain(*exec));

    std::vector<int32_t> expected;
    for (int g = 0; g < 5; ++g) {
        for (int32_t id : scanned) {
            if (id % 5 == g) expected.push_back(id);
        }
    }
    EXPECT_EQ(sorted, expected);
}

TEST_F(SortTest, SortsStringsAndDoubles) {
    seed(ROWS);
    auto by_name = sortOf(scan(), {"name"}, 8, 4);
    auto exec    = buildExecutor(ctx_.get(), by_name.get()).take();
    auto rows    = drain(*exec);
    ASSERT_EQ(rows.size(), static_cast<std::size_t>(ROWS));
    for (std::size_t i = 1; i < rows.size(); ++i) {
        EXPECT_LE(std::get<std::string>(rows[i - 1].row.get(2)),
                  std::get<std::string>(rows[i].row.get(2)));
    }

    auto by_score = sortOf(scan(), {"-score"}, 8, 4);
    auto exec2    = buildExecutor(ctx_.get(), by_score.get()).take();
    auto rows2    = drain(*exec2);
    for (std::size_t i = 1; i < rows2.size(); ++i) {
        EXPECT_GE(std::get<double>(rows2[i - 1].row.get(3)),
                  std::get<double>(rows2[i].row.get(3)));
    }
}

TEST_F(SortTest, PreservesRowContentsAndRids) {
    seed(20);
    auto plan = sortOf(scan(), {"id"}, 4, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);

    auto heap = ctx_->tableHeap(tableRef()).take();
    ASSERT_EQ(rows.size(), 20u);
    for (const Tuple& tuple : rows) {
        auto fetched = heap->getRow(tuple.rid);
        ASSERT_TRUE(fetched.isOk()) << fetched.error().message;
        EXPECT_EQ(fetched.value(), tuple.row);
    }
}

TEST_F(SortTest, EmptyInputCreatesNoFilesAndReturnsNothing) {
    auto plan = sortOf(scan(), {"id"});
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_TRUE(drain(*exec).empty());
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, InputExactlyOneRunLong) {
    seed(8);
    auto plan = sortOf(scan(), {"id"}, 8, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_EQ(ids(drain(*exec)), iota(0, 8));
}

TEST_F(SortTest, RunSizeOfOne) {
    seed(10);
    auto plan = sortOf(scan(), {"-id"}, 1, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto expected = iota(0, 10);
    std::reverse(expected.begin(), expected.end());
    EXPECT_EQ(ids(drain(*exec)), expected);
}

// ─── Lifecycle / cleanup ─────────────────────────────────────────────────────

TEST_F(SortTest, SpillFilesExistWhileStreamingAndAreGoneAfterTheLastNext) {
    seed(ROWS);
    // 100 is a multiple of the batch size, so the end of the file is only discovered by
    // the final next(), the one that returns false. That call must clean up.
    auto plan = sortOf(scan(), {"id"}, 5, 4);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    ASSERT_TRUE(exec->init().isOk());

    Tuple tuple;
    ASSERT_TRUE(exec->next(&tuple).value());
    EXPECT_EQ(tempFileCount(), 1u) << "the sorted output buffer lives on disk mid-stream";

    for (int i = 1; i < ROWS; ++i) {
        ASSERT_TRUE(exec->next(&tuple).value());
    }
    EXPECT_FALSE(exec->next(&tuple).value());
    EXPECT_EQ(tempFileCount(), 0u);
    EXPECT_FALSE(exec->next(&tuple).value()) << "once false, always false";
}

TEST_F(SortTest, OutputFileIsDeletedAsSoonAsItHasBeenReadToTheEnd) {
    seed(12);
    auto plan = sortOf(scan(), {"id"}, 5, 4); // batches of 5, 5, 2: the short one hits EOF
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    ASSERT_TRUE(exec->init().isOk());

    Tuple tuple;
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(exec->next(&tuple).value());
    }
    EXPECT_EQ(tempFileCount(), 1u);
    ASSERT_TRUE(exec->next(&tuple).value()); // loads the last, short batch
    EXPECT_EQ(tempFileCount(), 0u);
    ASSERT_TRUE(exec->next(&tuple).value());
    EXPECT_FALSE(exec->next(&tuple).value());
}

TEST_F(SortTest, AbandonedSortCleansUpInTheDestructor) {
    seed(ROWS);
    auto plan = sortOf(scan(), {"id"}, 5, 4);
    {
        auto  exec = buildExecutor(ctx_.get(), plan.get()).take();
        ASSERT_TRUE(exec->init().isOk());
        Tuple tuple;
        ASSERT_TRUE(exec->next(&tuple).value());
        EXPECT_EQ(tempFileCount(), 1u);
    }
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, ErrorDuringTheSortCleansUp) {
    seed(30);
    // The sort key compares an INT32 column with a string constant, so evaluating it
    // fails once runs are already on disk.
    auto child = scan();
    auto key   = ComparisonExpression::create(ComparisonType::LT, col(child->outputSchema(), "id"),
                                              ConstantExpression::create(Value{std::string("x")}));
    ASSERT_TRUE(key.isOk());
    std::vector<SortKey> keys;
    keys.push_back(SortKey{key.take(), true});
    auto plan = SortPlanNode::create(std::move(child), std::move(keys), 4, 2);
    ASSERT_TRUE(plan.isOk());

    auto  exec = buildExecutor(ctx_.get(), plan.value().get()).take();
    ASSERT_TRUE(exec->init().isOk());
    Tuple tuple;
    auto  result = exec->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, InitRewindsAndSortsAgain) {
    seed(40);
    auto plan = sortOf(scan(), {"id"}, 6, 3);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    EXPECT_EQ(ids(drain(*exec)), iota(0, 40));
    EXPECT_EQ(ids(drain(*exec)), iota(0, 40));

    // Rewind mid-stream.
    ASSERT_TRUE(exec->init().isOk());
    Tuple tuple;
    ASSERT_TRUE(exec->next(&tuple).value());
    EXPECT_EQ(ids(drain(*exec)), iota(0, 40));
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, NextBeforeInitFails) {
    auto plan = sortOf(scan(), {"id"});
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    Tuple tuple;
    auto  result = exec->next(&tuple);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ExecutorNotInitialized);
}

TEST_F(SortTest, TwoSortsInOnePlanUseDistinctFiles) {
    seed(ROWS);
    auto inner = sortOf(scan(), {"-id"}, 5, 3);
    auto outer = sortOf(std::move(inner), {"id"}, 7, 3);
    auto exec  = buildExecutor(ctx_.get(), outer.get()).take();
    EXPECT_EQ(ids(drain(*exec)), iota(0, ROWS));
    EXPECT_EQ(tempFileCount(), 0u);
}

// ─── In a pipeline ───────────────────────────────────────────────────────────

TEST_F(SortTest, FilterSortProjectPipeline) {
    seed(ROWS);
    auto scan_plan = scan();
    auto pred      = ComparisonExpression::create(
        ComparisonType::GE, col(scan_plan->outputSchema(), "id"),
        ConstantExpression::create(Value{int32_t{90}}));
    ASSERT_TRUE(pred.isOk());
    auto filtered = FilterPlanNode::create(std::move(scan_plan), pred.take());
    ASSERT_TRUE(filtered.isOk());
    auto sorted = sortOf(filtered.take(), {"-id"}, 3, 2);

    std::vector<AbstractExpression::Ref> exprs;
    exprs.push_back(col(sorted->outputSchema(), "id"));
    auto project = ProjectPlanNode::create(std::move(sorted), std::move(exprs), {"id"});
    ASSERT_TRUE(project.isOk());

    ExecutionEngine engine(ctx_.get());
    auto            rows = engine.execute(project.value().get());
    ASSERT_TRUE(rows.isOk()) << rows.error().message;
    ASSERT_EQ(rows.value().size(), 10u);
    for (int i = 0; i < 10; ++i) {
        EXPECT_EQ(std::get<int32_t>(rows.value()[i].get(0)), 99 - i);
    }
    EXPECT_EQ(tempFileCount(), 0u);
}

TEST_F(SortTest, SortingComputedColumnsAboveAProject) {
    seed(30);
    auto scan_plan = scan();
    std::vector<AbstractExpression::Ref> exprs;
    exprs.push_back(col(scan_plan->outputSchema(), "id"));
    exprs.push_back(col(scan_plan->outputSchema(), "score"));
    auto project = ProjectPlanNode::create(std::move(scan_plan), std::move(exprs), {"id", "score"});
    ASSERT_TRUE(project.isOk());
    auto plan = sortOf(project.take(), {"-score"}, 4, 2);
    auto exec = buildExecutor(ctx_.get(), plan.get()).take();
    auto rows = drain(*exec);
    ASSERT_EQ(rows.size(), 30u);
    EXPECT_EQ(std::get<int32_t>(rows.front().row.get(0)), 29);
    EXPECT_EQ(std::get<int32_t>(rows.back().row.get(0)), 0);
}
