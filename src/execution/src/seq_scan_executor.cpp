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

    iterator_    = heap_->begin(context()->transaction());
    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> SeqScanExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("SeqScanExecutor::next() called before init()"));
    }
    while (iterator_.isValid()) {
        auto row_result = iterator_.row();
        if (row_result.isErr()) {
            return Result<bool>::err(row_result.error());
        }

        out->rid = iterator_.rid();
        out->row = row_result.take();
        iterator_.next();

        if (const auto* predicate = plan_->predicate()) {
            auto matched = evaluatePredicate(*predicate, out->row, plan_->outputSchema());
            if (matched.isErr()) {
                return Result<bool>::err(matched.error());
            }
            if (!matched.value()) {
                continue;
            }
        }
        return Result<bool>::ok(true);
    }
    return Result<bool>::ok(false);
}

} // namespace execution
