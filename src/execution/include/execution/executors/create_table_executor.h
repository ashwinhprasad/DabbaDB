// src/execution/include/execution/executors/create_table_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/create_table_plan_node.h"

namespace execution {

// Creates the table's TableHeap and registers it in the catalog on the first
// next(), then emits one affected_rows row holding 0.
//
// The catalog is consulted BEFORE the heap is created, so a duplicate name fails
// without allocating pages that nothing would ever reference.
//
// The freshly created TableHeap is deliberately not kept. ExecutionContext owns the
// single authoritative heap per table (see execution_context.h) and opens it lazily
// on first use; holding a second instance here would recreate the stale
// last_page_id_ hazard that cache exists to prevent.
class CreateTableExecutor final : public AbstractExecutor {
public:
    CreateTableExecutor(ExecutionContext* context, const CreateTablePlanNode* plan);

    storage::Result<void> init() override;
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const CreateTablePlanNode* plan_;
    bool                       emitted_     = false;
    bool                       initialized_ = false;
};

} // namespace execution
