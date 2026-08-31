// src/execution/include/execution/execution_engine.h
#pragma once

#include "access_method/schema/row.h"
#include "execution/execution_context.h"
#include "execution/plans/abstract_plan_node.h"
#include "storage/common/result.h"

#include <vector>

namespace execution {

// The convenience driver: build the executor tree, init it, drain it.
//
// For a SELECT plan the result is the query's rows. For a DML plan it is a single
// row holding the affected-row count -- DML is not special-cased here, which is
// exactly the payoff of having Insert/Update/Delete emit a count row.
//
// Callers that need RIDs, or that want to stop early, should drive an executor
// tree from buildExecutor() directly instead.
class ExecutionEngine {
public:
    explicit ExecutionEngine(ExecutionContext* context) : context_(context) {}

    // LIFETIME: `plan` need only stay alive for the duration of the call; the
    // executor tree is built and destroyed inside it.
    storage::Result<std::vector<access_method::Row>> execute(const AbstractPlanNode* plan);

private:
    ExecutionContext* context_;
};

} // namespace execution
