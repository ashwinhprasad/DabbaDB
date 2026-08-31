// src/execution/include/execution/executors/filter_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/filter_plan_node.h"

namespace execution {

// Passes through only the child tuples whose predicate evaluates to true, with
// their RIDs intact. Non-matching tuples are discarded inside next(), which loops
// rather than returning a "no match" marker upward.
class FilterExecutor final : public AbstractExecutor {
public:
    FilterExecutor(ExecutionContext* context, const FilterPlanNode* plan,
                   AbstractExecutor::Ref child);

    storage::Result<void> init() override;

    // IMPORTANT: a predicate evaluation error PROPAGATES; it is not read as "this
    // row didn't match". Swallowing it would turn a type error into a silently
    // empty result set. Fails with TypeMismatch if the predicate yields a
    // non-BOOLEAN value for some row -- possible even though FilterPlanNode
    // checked returnType(), because a comparison's operands are only type-checked
    // per row.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const FilterPlanNode* plan_;
    AbstractExecutor::Ref child_;
    bool                  initialized_ = false;
};

} // namespace execution
