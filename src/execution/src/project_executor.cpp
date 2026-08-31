// src/execution/src/project_executor.cpp
#include "execution/executors/project_executor.h"

#include <vector>

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::Value;
using storage::Error;
using storage::Result;

ProjectExecutor::ProjectExecutor(ExecutionContext* context, const ProjectPlanNode* plan,
                                 AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> ProjectExecutor::init() {
    auto child_result = child_->init();
    if (child_result.isErr()) {
        return child_result;
    }
    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> ProjectExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("ProjectExecutor::next() called before init()"));
    }

    auto has_tuple = child_->next(&input_);
    if (has_tuple.isErr()) {
        return has_tuple;
    }
    if (!has_tuple.value()) {
        return Result<bool>::ok(false);
    }

    // Expressions were bound against the CHILD's output schema, not this node's.
    const access_method::Schema& input_schema = child_->outputSchema();

    std::vector<Value> values;
    values.reserve(plan_->expressions().size());
    for (const auto& expression : plan_->expressions()) {
        auto value_result = expression->evaluate(input_.row, input_schema);
        if (value_result.isErr()) {
            return Result<bool>::err(value_result.error());
        }
        values.push_back(value_result.take());
    }

    out->row = Row(std::move(values));
    out->rid = RID{}; // a computed row has no storage identity
    return Result<bool>::ok(true);
}

} // namespace execution
