// src/execution/include/execution/executors/insert_executor.h
#pragma once

#include "access_method/schema/row.h"
#include "execution/executors/abstract_executor.h"
#include "execution/plans/insert_plan_node.h"

#include <vector>

namespace execution {

// Inserts either the plan's literal rows or every row its child produces, then
// emits ONE row holding the affected-row count.
//
// WHY A COUNT ROW RATHER THAN A PLAIN COUNTER: it keeps DML inside the same
// next() contract as everything else, so ExecutionEngine::execute() needs no
// special case, and a later RETURNING clause or a Project stacked on top has
// somewhere to attach.
//
// init() materializes the child's output into pending_ BEFORE any write. For
// Insert that guards `INSERT INTO t SELECT * FROM t`: insertRow always appends to
// the table's last page, which the scan beneath has not reached yet, so a
// streaming insert would feed itself its own output forever.
class InsertExecutor final : public AbstractExecutor {
public:
    // `child` is null for INSERT ... VALUES.
    InsertExecutor(ExecutionContext* context, const InsertPlanNode* plan,
                   AbstractExecutor::Ref child);

    storage::Result<void> init() override;

    // Fails with InvalidRow if a row's value count or types do not match the
    // table's schema, RecordTooLarge if a CHAR/VARCHAR value exceeds its column's
    // declared length, or TypeMismatch if a value cannot be coerced to its
    // column's type.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    const InsertPlanNode*           plan_;
    AbstractExecutor::Ref           child_; // null for INSERT ... VALUES
    access_method::TableHeap*       heap_ = nullptr;
    std::vector<access_method::Row> pending_;
    bool                            emitted_     = false;
    bool                            initialized_ = false;
};

} // namespace execution
