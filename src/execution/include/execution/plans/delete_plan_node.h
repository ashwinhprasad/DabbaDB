// src/execution/include/execution/plans/delete_plan_node.h
#pragma once

#include "execution/plan_common.h"
#include "execution/plans/abstract_plan_node.h"

namespace execution {

// Tombstones every row its child produces. Only the RID is used, so in principle
// the child's output schema is unconstrained -- but a projected tuple carries no
// RID, so create() insists the child produces whole rows of the target table,
// which is the only shape that can actually supply one.
//
// Output schema is affectedRowsSchema().
class DeletePlanNode final : public AbstractPlanNode {
public:
    // Fails with PlanInvalid if child is null, and InvalidRow if the child's
    // output schema does not match the target table's.
    static storage::Result<AbstractPlanNode::Ref>
        create(TableRef table, AbstractPlanNode::Ref child);

    PlanNodeType    type()  const override { return PlanNodeType::Delete; }
    const TableRef& table() const { return table_; }

private:
    DeletePlanNode(access_method::Schema output_schema, TableRef table,
                   AbstractPlanNode::Ref child);

    TableRef table_;
};

} // namespace execution
