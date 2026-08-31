// src/execution/src/execution_engine.cpp
#include "execution/execution_engine.h"

#include "execution/executor_factory.h"
#include "execution/tuple.h"

namespace execution {

using access_method::Row;
using storage::Result;

Result<std::vector<Row>> ExecutionEngine::execute(const AbstractPlanNode* plan) {
    auto executor_result = buildExecutor(context_, plan);
    if (executor_result.isErr()) {
        return Result<std::vector<Row>>::err(executor_result.error());
    }
    AbstractExecutor::Ref executor = executor_result.take();

    auto init_result = executor->init();
    if (init_result.isErr()) {
        return Result<std::vector<Row>>::err(init_result.error());
    }

    std::vector<Row> rows;
    Tuple            tuple;
    for (;;) {
        auto has_tuple = executor->next(&tuple);
        if (has_tuple.isErr()) {
            return Result<std::vector<Row>>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            break;
        }
        rows.push_back(tuple.row);
    }

    return Result<std::vector<Row>>::ok(std::move(rows));
}

} // namespace execution
