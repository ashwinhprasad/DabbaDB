// src/execution/src/delete_plan_node.cpp
#include "execution/plans/delete_plan_node.h"

namespace execution {

using access_method::Schema;
using storage::Error;
using storage::Result;

DeletePlanNode::DeletePlanNode(Schema output_schema, TableRef table, AbstractPlanNode::Ref child)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      table_(std::move(table)) {}

Result<AbstractPlanNode::Ref> DeletePlanNode::create(TableRef table, AbstractPlanNode::Ref child) {
    if (child == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A DELETE needs a child plan node to supply RIDs"));
    }
    if (!schemasMatch(child->outputSchema(), table.schema)) {
        return Result<AbstractPlanNode::Ref>::err(Error::invalidRow(
            "A DELETE's child must produce whole rows of table '" + table.table_name
            + "'; a projection cannot sit between them, because it carries no RID"));
    }

    auto schema_result = affectedRowsSchema();
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(
        new DeletePlanNode(schema_result.take(), std::move(table), std::move(child))));
}

} // namespace execution
