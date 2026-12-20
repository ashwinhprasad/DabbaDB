// src/execution/src/seq_scan_executor.cpp
#include "execution/executors/seq_scan_executor.h"

#include "execution/predicate.h"

namespace execution {

using storage::Error;
using storage::Result;

SeqScanExecutor::SeqScanExecutor(ExecutionContext* context, const SeqScanPlanNode* plan)
    : AbstractExecutor(context), plan_(plan) {}

Result<void> SeqScanExecutor::init() {
    auto heap_result = context()->tableHeap(plan_->table());
    if (heap_result.isErr()) {
        return Result<void>::err(heap_result.error());
    }
    heap_ = heap_result.take();

    // The plan's schema came from dabbadb_columns; the heap's came from the table's
    // own header page. They are written at different times by different code
    // paths, so a disagreement means the catalog and the table have drifted apart
    // and every column index in this plan is suspect.
    if (!schemasMatch(heap_->schema(), plan_->outputSchema())) {
        return Result<void>::err(Error::catalogCorrupted(
            "The catalog's schema for table '" + plan_->table().table_name
            + "' does not match the schema stored on its header page"));
    }

    spec_.lock_mode = plan_->rowLockMode();
    if (const auto* predicate = plan_->predicate()) {
        const access_method::Schema& schema = plan_->outputSchema();
        spec_.cheap_predicate = predicate->isTrivial();
        spec_.predicate = [predicate, &schema](const access_method::Row& row) {
            return evaluatePredicate(*predicate, row, schema);
        };
    }

    auto first = heap_->beginScan(context()->transaction(), spec_.lock_mode);
    if (first.isErr()) {
        return Result<void>::err(first.error());
    }
    next_page_  = first.value();
    buffer_.clear();
    buffer_pos_ = 0;
    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> SeqScanExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("SeqScanExecutor::next() called before init()"));
    }
    while (buffer_pos_ >= buffer_.size()) {
        if (next_page_ == storage::INVALID_LOGICAL_PAGE_ID) {
            return Result<bool>::ok(false);
        }
        auto page = heap_->scanPage(next_page_, context()->transaction(), spec_);
        if (page.isErr()) {
            return Result<bool>::err(page.error());
        }
        auto scanned = page.take();
        next_page_   = scanned.next_page_id;
        buffer_      = std::move(scanned.rows);
        buffer_pos_  = 0;
    }

    auto& row = buffer_[buffer_pos_++];
    out->rid  = row.rid;
    out->row  = std::move(row.row);
    return Result<bool>::ok(true);
}

} // namespace execution
