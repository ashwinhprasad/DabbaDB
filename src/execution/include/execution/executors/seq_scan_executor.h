// src/execution/include/execution/executors/seq_scan_executor.h
#pragma once

#include "access_method/heap/table_iterator.h"
#include "execution/executors/abstract_executor.h"
#include "execution/plans/seq_scan_plan_node.h"

namespace execution {

// Streams every live row of a table, in page-chain order, each with its RID.
// Tombstoned slots are skipped by TableIterator, not by this executor.
//
// LIFETIME: iterator_ borrows a `const Schema*` that points INTO the TableHeap
// (see TableHeap::begin). The heap is owned by the ExecutionContext, not by this
// executor, so it outlives both the iterator and the executor. That is also why a
// DML executor above this scan and this scan itself operate on the same TableHeap
// object -- see execution_context.h for why sharing it is mandatory.
class SeqScanExecutor final : public AbstractExecutor {
public:
    SeqScanExecutor(ExecutionContext* context, const SeqScanPlanNode* plan);

    // Opens (or reuses) the table's TableHeap and positions the iterator at the
    // first live row. Fails with CatalogCorrupted if the heap header's schema
    // disagrees with the catalog-derived schema the plan was built against, plus
    // whatever TableHeap::open returns.
    storage::Result<void> init() override;
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const SeqScanPlanNode*       plan_;
    access_method::TableHeap*    heap_ = nullptr; // owned by the ExecutionContext
    access_method::TableIterator iterator_;
    bool                         initialized_ = false;
};

} // namespace execution
