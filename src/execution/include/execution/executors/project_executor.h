// src/execution/include/execution/executors/project_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/project_plan_node.h"

namespace execution {

// Evaluates one expression per output column against each input tuple, building
// a fresh Row in the plan node's output schema.
//
// IMPORTANT: the output RID is reset to its invalid sentinel. A projected tuple
// is a computed value with no storage identity, and pretending otherwise would
// let a Delete above a Project tombstone rows it never actually selected. The
// Update and Delete plan nodes reject such a child outright.
class ProjectExecutor final : public AbstractExecutor {
public:
    ProjectExecutor(ExecutionContext* context, const ProjectPlanNode* plan,
                    AbstractExecutor::Ref child);

    storage::Result<void> init() override;
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const ProjectPlanNode* plan_;
    AbstractExecutor::Ref  child_;
    Tuple                  input_; // reused across rows to avoid per-row reallocation
    bool                   initialized_ = false;
};

} // namespace execution
