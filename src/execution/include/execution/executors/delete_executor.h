// src/execution/include/execution/executors/delete_executor.h
#pragma once

#include "access_method/heap/rid.h"
#include "execution/executors/abstract_executor.h"
#include "execution/plans/delete_plan_node.h"

#include <vector>

namespace execution {

// Tombstones every row its child produces, then emits ONE row holding the
// affected-row count.
//
// init() drains the child into pending_ before any write, for the same reason
// UpdateExecutor does (see update_executor.h for the full argument). Deleting
// while the scan below is live is latch-safe -- TableIterator holds no page guard
// between calls -- but freezing the RID set first keeps all three DML executors
// on one shape and makes the read phase provably finished before the write phase
// starts.
class DeleteExecutor final : public AbstractExecutor {
public:
    DeleteExecutor(ExecutionContext* context, const DeletePlanNode* plan,
                   AbstractExecutor::Ref child);

    storage::Result<void> init() override;

    // Fails with RecordNotFound if a materialized RID is no longer live -- which
    // means something else removed it between init() and here.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const DeletePlanNode*           plan_;
    AbstractExecutor::Ref           child_;
    access_method::TableHeap*       heap_ = nullptr;
    std::vector<access_method::RID> pending_;
    bool                            emitted_     = false;
    bool                            initialized_ = false;
};

} // namespace execution
