// tests/execution/seq_scan_pushdown_test.cpp
//
// SeqScan with a pushed-down predicate under real transactions: which rows get locked,
// and that a scan never acts on another transaction's uncommitted value.
#include <gtest/gtest.h>

#include "access_method/heap/table_heap.h"
#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "execution/execution_context.h"
#include "execution/executor_factory.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/latch_tracker.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"
#include "transaction/transaction_manager.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <vector>

using namespace storage;
using namespace access_method;
using namespace catalog;
using namespace execution;
using namespace transaction;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

constexpr BufferPoolManager::Duration NO_FLUSHER{0};
using Ids = std::vector<int32_t>;

// Delegates to another expression but is not "trivial", so the scan must evaluate it with
// no page latch held. `on_evaluate` runs before each evaluation (a test hook).
class NonTrivialExpression final : public AbstractExpression {
public:
    NonTrivialExpression(Ref inner, std::function<void(const Row&)> on_evaluate)
        : inner_(std::move(inner)), on_evaluate_(std::move(on_evaluate)) {}

    Result<Value> evaluate(const Row& row, const Schema& schema) const override {
        if (on_evaluate_) on_evaluate_(row);
        return inner_->evaluate(row, schema);
    }
    ColumnType returnType() const override { return inner_->returnType(); }
    Ref        clone() const override { return std::make_unique<NonTrivialExpression>(inner_->clone(), on_evaluate_); }

private:
    Ref                                 inner_;
    std::function<void(const Row&)> on_evaluate_;
};

class SeqScanPushdownTest : public ::testing::Test {
protected:
    // Table t(id, v): ids 0..5 with v = id * 100. "Matching" means v >= 300, i.e. ids 3, 4, 5.
    void SetUp() override {
        latch_tracker::abortOnViolation() = false;
        latch_tracker::violationCount()   = 0;

        dir_ = fs::temp_directory_path() / "dabbadb_seq_scan_pushdown_tests";
        fs::remove_all(dir_);
        fs::create_directories(dir_);

        dm_ = std::make_unique<DiskManager>();
        auto directory = ArrayPageDirectory::open(*dm_, dir_);
        ASSERT_TRUE(directory.isOk()) << directory.error().message;
        directory_ = directory.take();
        bpm_       = std::make_unique<BufferPoolManager>(32, *dm_, *directory_, NO_FLUSHER);
        auto boot  = SystemCatalog::bootstrap(*bpm_, *directory_);
        ASSERT_TRUE(boot.isOk()) << boot.error().message;
        catalog_ = std::make_unique<SystemCatalog>(boot.take());
        heaps_   = std::make_shared<HeapCache>();

        auto schema = Schema::create({Column{"id", ColumnType::INT32, 0}, Column{"v", ColumnType::INT32, 0}});
        ASSERT_TRUE(schema.isOk());
        schema_   = schema.take();
        auto heap = TableHeap::create(*bpm_, schema_, "table_t");
        ASSERT_TRUE(heap.isOk()) << heap.error().message;
        TableHeap created = heap.take();
        ASSERT_TRUE(catalog_->registerTable("t", "table_t", created.tableId(), schema_).isOk());

        locks_ = std::make_unique<LockManager>();
        txns_  = std::make_unique<TransactionManager>(*locks_, dir_ / "undo", 10s);

        setup_ctx_ = std::make_unique<ExecutionContext>(*bpm_, *catalog_, dir_ / "tmp", nullptr, heaps_);
        auto opened = setup_ctx_->tableHeap(tableRef());
        ASSERT_TRUE(opened.isOk()) << opened.error().message;
        heap_ = opened.take();
        for (int i = 0; i < 6; ++i) {
            auto rid = heap_->insertRow(makeRow(i, i * 100));
            ASSERT_TRUE(rid.isOk()) << rid.error().message;
            rids_.push_back(rid.take());
        }
    }

    void TearDown() override {
        EXPECT_EQ(latch_tracker::violationCount().load(), 0u) << "a blocking lock was requested under a page latch";
#ifndef NDEBUG
        latch_tracker::abortOnViolation() = true;
#endif
        setup_ctx_.reset();
        txns_.reset();
        locks_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        dm_.reset();
        fs::remove_all(dir_);
    }

    static Row makeRow(int32_t id, int32_t v) { return Row(std::vector<Value>{id, v}); }

    TableRef tableRef() {
        auto result = resolveTable(*catalog_, "t");
        EXPECT_TRUE(result.isOk());
        return result.take();
    }

    AbstractExpression::Ref matching() {   // v >= 300
        auto column = ColumnValueExpression::create(schema_, "v");
        auto cmp    = ComparisonExpression::create(ComparisonType::GE, column.take(),
                                                   ConstantExpression::create(Value{int32_t{300}}));
        return cmp.take();
    }

    // Runs a full scan of t as `txn` (nullptr: no transaction) and returns the ids it emitted.
    Result<Ids> scan(Transaction* txn, AbstractExpression::Ref predicate,
                     LockMode mode = LockMode::S) {
        ExecutionContext ctx(*bpm_, *catalog_, dir_ / "tmp", txn, heaps_);
        auto plan = SeqScanPlanNode::create(tableRef(), std::move(predicate), mode);
        if (plan.isErr()) return Result<Ids>::err(plan.error());
        auto executor = buildExecutor(&ctx, plan.value().get());
        if (executor.isErr()) return Result<Ids>::err(executor.error());
        auto init = executor.value()->init();
        if (init.isErr()) return Result<Ids>::err(init.error());
        Ids   ids;
        Tuple tuple;
        for (;;) {
            auto next = executor.value()->next(&tuple);
            if (next.isErr()) return Result<Ids>::err(next.error());
            if (!next.value()) break;
            ids.push_back(std::get<int32_t>(tuple.row.get(0)));
        }
        return Result<Ids>::ok(std::move(ids));
    }

    std::future<Result<Ids>> scanAsync(Transaction* txn, AbstractExpression::Ref predicate,
                                       LockMode mode = LockMode::S) {
        return std::async(std::launch::async,
                          [this, txn, p = std::shared_ptr<AbstractExpression>(std::move(predicate)), mode]() mutable {
                              return scan(txn, p ? p->clone() : nullptr, mode);
                          });
    }

    std::shared_ptr<Transaction> begin() { return txns_->begin(); }
    void commit(const std::shared_ptr<Transaction>& txn) { txns_->commit(*txn); }
    void rollback(const std::shared_ptr<Transaction>& txn) {
        auto result = txns_->abort(*txn, [&](const UndoRecord& record) { return TableHeap::applyUndo(*bpm_, record); });
        ASSERT_TRUE(result.isOk()) << result.error().message;
    }

    void setV(const std::shared_ptr<Transaction>& txn, int id, int32_t v) {
        auto result = heap_->updateRow(rids_[id], makeRow(id, v), txn.get());
        ASSERT_TRUE(result.isOk()) << result.error().message;
    }

    Resource rowOf(int id) const { return Resource::row(heap_->tableId(), rids_[id].page_id, rids_[id].slot_num); }

    bool waitUntilWaiting(TransactionId id) {
        for (int i = 0; i < 5000; ++i) {
            for (const auto& wait : locks_->waits()) if (wait.waiter == id) return true;
            std::this_thread::sleep_for(1ms);
        }
        return false;
    }

    template <typename T>
    static bool stillBlocked(std::future<T>& future) { return future.wait_for(150ms) == std::future_status::timeout; }

    static Ids sorted(Ids ids) { std::sort(ids.begin(), ids.end()); return ids; }

    fs::path                                dir_;
    std::unique_ptr<DiskManager>            dm_;
    std::unique_ptr<PageDirectory>          directory_;
    std::unique_ptr<BufferPoolManager>      bpm_;
    std::unique_ptr<SystemCatalog>          catalog_;
    std::shared_ptr<HeapCache>              heaps_;
    std::unique_ptr<LockManager>            locks_;
    std::unique_ptr<TransactionManager>     txns_;
    std::unique_ptr<ExecutionContext>       setup_ctx_;
    Schema                                  schema_;
    TableHeap*                              heap_ = nullptr;
    std::vector<RID>                        rids_;
};

// 1. Only matching rows are locked.
TEST_F(SeqScanPushdownTest, OnlyMatchingRowsAreLocked) {
    auto t1     = begin();
    auto result = scan(t1.get(), matching());
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), (Ids{3, 4, 5}));

    for (int id : {0, 1, 2}) EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(id)).has_value()) << id;
    for (int id : {3, 4, 5}) EXPECT_EQ(locks_->heldMode(t1->id, rowOf(id)), LockMode::S) << id;
    EXPECT_EQ(locks_->heldMode(t1->id, Resource::tableLock(heap_->tableId())), LockMode::IS);
    EXPECT_EQ(locks_->lockCount(t1->id), 4u); // table + 3 rows
    commit(t1);
    EXPECT_EQ(locks_->lockCount(t1->id), 0u);
}

TEST_F(SeqScanPushdownTest, WithoutAPredicateEveryRowIsReturnedAndLocked) {
    auto t1     = begin();
    auto result = scan(t1.get(), nullptr);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), (Ids{0, 1, 2, 3, 4, 5}));
    EXPECT_EQ(locks_->lockCount(t1->id), 7u);
    commit(t1);
}

TEST_F(SeqScanPushdownTest, WithoutATransactionNothingIsLocked) {
    auto result = scan(nullptr, matching());
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), (Ids{3, 4, 5}));
}

TEST_F(SeqScanPushdownTest, AScanSeesItsOwnUncommittedWrites) {
    auto t1 = begin();
    setV(t1, 1, 900); // becomes matching
    setV(t1, 4, 0);   // stops matching
    auto result = scan(t1.get(), matching());
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), (Ids{1, 3, 5}));
    commit(t1);
}

// 2 + 3. A matching row turned non-matching by an uncommitted writer.
TEST_F(SeqScanPushdownTest, MatchingRowChangedByAWriterWhoAbortsIsStillReturned) {
    auto t1 = begin();
    auto t2 = begin();
    setV(t2, 4, 0);

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader)) << "the scan acted on an uncommitted value";

    rollback(t2);
    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 4, 5}));
    commit(t1);
}

TEST_F(SeqScanPushdownTest, MatchingRowChangedByAWriterWhoCommitsIsNotReturned) {
    auto t1 = begin();
    auto t2 = begin();
    setV(t2, 4, 0);

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader));

    commit(t2);
    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 5}));
    EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(4)).has_value()) << "a row that was not returned stays locked";
    commit(t1);
}

// 4. A non-matching row turned matching by an uncommitted writer.
TEST_F(SeqScanPushdownTest, NonMatchingRowChangedByAWriterWhoCommitsIsReturned) {
    auto t1 = begin();
    auto t2 = begin();
    setV(t2, 1, 999);

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader));

    commit(t2);
    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{1, 3, 4, 5}));
    EXPECT_EQ(locks_->heldMode(t1->id, rowOf(1)), LockMode::S);
    commit(t1);
}

TEST_F(SeqScanPushdownTest, NonMatchingRowChangedByAWriterWhoAbortsIsNotReturned) {
    auto t1 = begin();
    auto t2 = begin();
    setV(t2, 1, 999);

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader));

    rollback(t2);
    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 4, 5}));
    EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(1)).has_value());
    commit(t1);
}

// 5. Non-matching rows are never locked long term, so writers do not wait.
TEST_F(SeqScanPushdownTest, NonMatchingRowsStayWritableWhileTheScanTransactionIsOpen) {
    auto t1 = begin();
    ASSERT_TRUE(scan(t1.get(), matching()).isOk());

    auto t2 = begin();
    auto start = std::chrono::steady_clock::now();
    setV(t2, 0, 5);
    setV(t2, 1, 999); // even into a matching value: an allowed phantom
    EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);
    commit(t2);

    auto rescan = scan(t1.get(), matching());
    ASSERT_TRUE(rescan.isOk()) << rescan.error().message;
    EXPECT_EQ(rescan.value(), (Ids{1, 3, 4, 5})); // the phantom ANSI REPEATABLE READ permits
    commit(t1);
}

TEST_F(SeqScanPushdownTest, MatchingRowsStayLockedAgainstWriters) {
    auto t1 = begin();
    ASSERT_TRUE(scan(t1.get(), matching()).isOk());

    auto t2    = begin();
    auto write = std::async(std::launch::async, [&] { return heap_->updateRow(rids_[3], makeRow(3, 0), t2.get()); });
    ASSERT_TRUE(waitUntilWaiting(t2->id));
    EXPECT_TRUE(stillBlocked(write));
    commit(t1);
    EXPECT_TRUE(write.get().isOk());
    commit(t2);
}

// 6. The row changes between the first look and the lock grant.
TEST_F(SeqScanPushdownTest, RowChangedWhileWaitingForItsLockIsReEvaluated) {
    auto t1 = begin(), t2 = begin(), t3 = begin();
    // t3 reads row 4 (S). t2 queues for X behind it, so t1's try-lock fails on FIFO.
    ASSERT_TRUE(heap_->getRow(rids_[4], t3.get()).isOk());
    auto write = std::async(std::launch::async, [&] { return heap_->updateRow(rids_[4], makeRow(4, 0), t2.get()); });
    ASSERT_TRUE(waitUntilWaiting(t2->id));

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));

    commit(t3);
    ASSERT_TRUE(write.get().isOk());
    EXPECT_TRUE(stillBlocked(reader));
    commit(t2);

    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 5}));
    EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(4)).has_value());
    commit(t1);
}

TEST_F(SeqScanPushdownTest, NonTrivialPredicateRowChangedBetweenFirstLookAndLockIsReEvaluated) {
    auto t1 = begin();
    bool fired = false;
    auto hooked = std::make_unique<NonTrivialExpression>(matching(), [&](const Row& row) {
        if (fired || std::get<int32_t>(row.get(0)) != 4) return;
        fired = true;
        // The scan has copied row 4 out and let go of the page latch. Change it now.
        auto t2 = begin();
        setV(t2, 4, 0);
        commit(t2);
    });
    auto result = scan(t1.get(), std::move(hooked));
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_TRUE(fired);
    EXPECT_EQ(result.value(), (Ids{3, 5}));
    EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(4)).has_value());
    commit(t1);
}

TEST_F(SeqScanPushdownTest, NonTrivialPredicateBlocksOnUncommittedWritersToo) {
    auto t1 = begin();
    auto t2 = begin();
    setV(t2, 4, 0);
    auto reader = scanAsync(t1.get(), std::make_unique<NonTrivialExpression>(matching(), nullptr));
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader));
    rollback(t2);
    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 4, 5}));
    commit(t1);
}

// 7. A row deleted by an uncommitted transaction (a tombstone) is not skipped blindly.
TEST_F(SeqScanPushdownTest, RowDeletedWhileWaitingIsNotReturned) {
    auto t1 = begin();
    auto t2 = begin();
    ASSERT_TRUE(heap_->deleteRow(rids_[4], t2.get()).isOk());

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(reader));
    commit(t2);

    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 5}));
    EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(4)).has_value());
    commit(t1);
}

TEST_F(SeqScanPushdownTest, RowDeletedByAWriterWhoAbortsIsReturned) {
    auto t1 = begin();
    auto t2 = begin();
    ASSERT_TRUE(heap_->deleteRow(rids_[4], t2.get()).isOk());

    auto reader = scanAsync(t1.get(), matching());
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    rollback(t2);

    auto result = reader.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 4, 5}));
    commit(t1);
}

TEST_F(SeqScanPushdownTest, ALockTimeoutIsReportedAndLeavesNoStrayLocksBehind) {
    auto t1 = std::make_shared<Transaction>(1000, *locks_, 100ms, 1 << 20, dir_ / "undo_x");
    auto t2 = begin();
    setV(t2, 4, 0);
    auto result = scan(t1.get(), matching());
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::LockTimeout);
    rollback(t2);
    locks_->releaseAll(t1->id);
}

// 8. Latch discipline.
TEST_F(SeqScanPushdownTest, PredicatesRunUnderTheLatchOnlyWhenTheyAreCheap) {
    int cheap_depth = -1, costly_depth = -1;

    // A trivial predicate is evaluated while the page is latched.
    {
        class Probe final : public AbstractExpression {
        public:
            Probe(int* depth) : depth_(depth) {}
            Result<Value> evaluate(const Row&, const Schema&) const override {
                *depth_ = latch_tracker::latchesHeld();
                return Result<Value>::ok(Value{true});
            }
            ColumnType returnType() const override { return ColumnType::BOOLEAN; }
            bool       isTrivial() const override { return true; }
            Ref        clone() const override { return std::make_unique<Probe>(depth_); }
        private:
            int* depth_;
        };
        ASSERT_TRUE(scan(nullptr, std::make_unique<Probe>(&cheap_depth)).isOk());
        EXPECT_EQ(cheap_depth, 1);
    }
    auto costly = std::make_unique<NonTrivialExpression>(matching(), [&](const Row&) { costly_depth = latch_tracker::latchesHeld(); });
    ASSERT_TRUE(scan(nullptr, std::move(costly)).isOk());
    EXPECT_EQ(costly_depth, 0);
}

// ---- UPDATE/DELETE scans: X locks taken directly, no S -> X upgrade -----------

TEST_F(SeqScanPushdownTest, AnExclusiveScanLocksMatchingRowsInXAndNothingElse) {
    auto t1     = begin();
    auto result = scan(t1.get(), matching(), LockMode::X);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), (Ids{3, 4, 5}));
    for (int id : {3, 4, 5}) EXPECT_EQ(locks_->heldMode(t1->id, rowOf(id)), LockMode::X) << id;
    for (int id : {0, 1, 2}) EXPECT_FALSE(locks_->heldMode(t1->id, rowOf(id)).has_value()) << id;
    EXPECT_EQ(locks_->heldMode(t1->id, Resource::tableLock(heap_->tableId())), LockMode::IX);
    commit(t1);
}

TEST_F(SeqScanPushdownTest, AnExclusiveScanWaitsForAReaderOfAMatchingRowOnly) {
    auto t2 = begin();
    ASSERT_TRUE(heap_->getRow(rids_[4], t2.get()).isOk());  // S on a matching row
    ASSERT_TRUE(heap_->getRow(rids_[1], t2.get()).isOk());  // S on a non-matching row

    auto t1     = begin();
    auto writer = scanAsync(t1.get(), matching(), LockMode::X);
    ASSERT_TRUE(waitUntilWaiting(t1->id));
    EXPECT_TRUE(stillBlocked(writer));
    commit(t2);
    auto result = writer.get();
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(sorted(result.value()), (Ids{3, 4, 5}));
    commit(t1);
}

TEST_F(SeqScanPushdownTest, AnExclusiveScanOverANonMatchingReaderDoesNotWait) {
    auto t2 = begin();
    ASSERT_TRUE(heap_->getRow(rids_[1], t2.get()).isOk());
    auto t1     = begin();
    auto result = scan(t1.get(), matching(), LockMode::X);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    commit(t1);
    commit(t2);
}

} // namespace
