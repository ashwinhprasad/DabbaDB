// src/execution/src/filter_executor.cpp
#include "execution/executors/filter_executor.h"

#include "execution/value_compare.h"

#include <variant>

namespace execution {

using storage::Error;
using storage::Result;

FilterExecutor::FilterExecutor(ExecutionContext* context, const FilterPlanNode* plan,
                               AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> FilterExecutor::init() {
    auto child_result = child_->init();
    if (child_result.isErr()) {
        return child_result;
    }
    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> FilterExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("FilterExecutor::next() called before init()"));
    }

    for (;;) {
        auto has_tuple = child_->next(out);
        if (has_tuple.isErr()) {
            return has_tuple;
        }
        if (!has_tuple.value()) {
            return Result<bool>::ok(false);
        }

        auto predicate_result = plan_->predicate()->evaluate(out->row, child_->outputSchema());
        if (predicate_result.isErr()) {
            return Result<bool>::err(predicate_result.error());
        }
        if (!std::holds_alternative<bool>(predicate_result.value())) {
            return Result<bool>::err(Error::typeMismatch(
                "A filter predicate must evaluate to BOOLEAN, but it produced "
                + typeNameOf(predicate_result.value())));
        }
        if (std::get<bool>(predicate_result.value())) {
            return Result<bool>::ok(true);
        }
        // No match: pull the next tuple over the same `out` buffer.
    }
}

} // namespace execution
