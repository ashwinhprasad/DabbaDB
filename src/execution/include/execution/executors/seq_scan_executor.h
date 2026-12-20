// src/execution/include/execution/executors/seq_scan_executor.h
#pragma once

#include "access_method/heap/table_heap.h"
#include "execution/executors/abstract_executor.h"
#include "execution/plans/seq_scan_plan_node.h"

namespace execution {

// Streams the live rows of a table that satisfy the plan's optional predicate, in page-chain
// order, each with its RID. It reads one page at a time through TableHeap::scanPage, which
// evaluates the predicate and takes row locks only on matching rows; see there for the
// locking algorithm and the isolation semantics.
//
// The heap is owned by the ExecutionContext, not by this executor, so it outlives the
// executor. A DML executor above this scan and the scan itself operate on the same
// TableHeap object -- see execution_context.h for why sharing it is mandatory.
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
    access_method::ScanSpec      spec_;
    std::vector<access_method::ScannedRow> buffer_; // the current page's output
    std::size_t                  buffer_pos_ = 0;
    storage::LogicalPageId       next_page_  = storage::INVALID_LOGICAL_PAGE_ID;
    bool                         initialized_ = false;
};

} // namespace execution
