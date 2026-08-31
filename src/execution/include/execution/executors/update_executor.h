// src/execution/include/execution/executors/update_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/update_plan_node.h"

#include <vector>

namespace execution {

// Rewrites every row its child produces, then emits ONE row holding the
// affected-row count.
//
// THE HALLOWEEN PROBLEM, AND WHY init() DRAINS THE CHILD:
// heap_page::insertRecord reuses the earliest tombstoned slot with enough room,
// and TableHeap::insertRow always targets the table's last page. If this executor
// rewrote rows while the SeqScan below it was still live, a relocated row could
// land at or after the scan cursor -- and would then be visited again, rewritten
// again, and so on. `UPDATE t SET n = n + 1` would never terminate and the table
// would grow until OutOfSpace. init() therefore drains the entire child into
// pending_ before a single byte is written: the read phase finishes before the
// write phase begins, and no assumption about physical layout is needed to make
// that true.
//
// TableHeap::updateRow's in-place path -- which preserves the RID whenever the new
// record fits, i.e. always for a schema with no VARCHAR column -- is a real second
// line of defence, but it is an optimization, not the fix: the growing path still
// relocates and would still re-expose the row.
//
// COST: pending_ holds the whole child result in memory. That is the standard
// pre-MVCC trade-off; the streaming alternatives (a RID snapshot, a
// highest-RID-visited watermark) are not worth their complexity here.
//
// SET expressions are evaluated against the OLD row, so `SET a = b, b = a` swaps
// rather than duplicating -- SQL semantics.
class UpdateExecutor final : public AbstractExecutor {
public:
    UpdateExecutor(ExecutionContext* context, const UpdatePlanNode* plan,
                   AbstractExecutor::Ref child);

    storage::Result<void> init() override;

    // Fails with RecordNotFound if a materialized RID is no longer live, and with
    // TypeMismatch / InvalidRow / RecordTooLarge from the rewrite itself.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const UpdatePlanNode*     plan_;
    AbstractExecutor::Ref     child_;
    access_method::TableHeap* heap_ = nullptr;
    std::vector<Tuple>        pending_;
    bool                      emitted_     = false;
    bool                      initialized_ = false;
};

} // namespace execution
