// src/execution/src/insert_plan_node.cpp
#include "execution/plans/insert_plan_node.h"

namespace execution {

using access_method::Row;
using access_method::Schema;
using storage::Error;
using storage::Result;

InsertPlanNode::InsertPlanNode(Schema output_schema, TableRef table,
                               AbstractPlanNode::Ref child, std::vector<Row> rows)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      table_(std::move(table)), rows_(std::move(rows)) {}

Result<AbstractPlanNode::Ref> InsertPlanNode::create(TableRef table, std::vector<Row> rows) {
    if (rows.empty()) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("An INSERT ... VALUES needs at least one row"));
    }
    auto schema_result = affectedRowsSchema();
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new InsertPlanNode(
        schema_result.take(), std::move(table), nullptr, std::move(rows))));
}

Result<AbstractPlanNode::Ref> InsertPlanNode::create(TableRef table, AbstractPlanNode::Ref child) {
    if (child == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("An INSERT ... SELECT needs a child plan node"));
    }
    if (!schemasMatch(child->outputSchema(), table.schema)) {
        return Result<AbstractPlanNode::Ref>::err(Error::invalidRow(
            "The child's output schema does not match the schema of table '" + table.table_name
            + "'"));
    }
    auto schema_result = affectedRowsSchema();
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new InsertPlanNode(
        schema_result.take(), std::move(table), std::move(child), {})));
}

} // namespace execution
