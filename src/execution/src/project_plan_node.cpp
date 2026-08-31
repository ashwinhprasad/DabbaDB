// src/execution/src/project_plan_node.cpp
#include "execution/plans/project_plan_node.h"

#include "access_method/schema/column.h"

namespace execution {

using access_method::Column;
using access_method::Schema;
using storage::Error;
using storage::Result;

ProjectPlanNode::ProjectPlanNode(Schema output_schema, AbstractPlanNode::Ref child,
                                 std::vector<AbstractExpression::Ref> expressions)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      expressions_(std::move(expressions)) {}

Result<AbstractPlanNode::Ref> ProjectPlanNode::create(
    AbstractPlanNode::Ref child, std::vector<AbstractExpression::Ref> expressions,
    std::vector<std::string> aliases) {
    if (child == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A projection needs a child plan node"));
    }
    if (expressions.empty()) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A projection needs at least one expression"));
    }
    if (expressions.size() != aliases.size()) {
        return Result<AbstractPlanNode::Ref>::err(Error::planInvalid(
            "A projection needs one alias per expression: got "
            + std::to_string(expressions.size()) + " expressions and "
            + std::to_string(aliases.size()) + " aliases"));
    }

    std::vector<Column> columns;
    columns.reserve(expressions.size());
    for (std::size_t index = 0; index < expressions.size(); ++index) {
        if (expressions[index] == nullptr) {
            return Result<AbstractPlanNode::Ref>::err(Error::planInvalid(
                "Projection expression " + std::to_string(index) + " is null"));
        }
        columns.push_back(Column{std::move(aliases[index]), expressions[index]->returnType(),
                                 expressions[index]->returnLength()});
    }

    // Schema::create is what rejects a duplicate or oversized alias, so the
    // planner surfaces SchemaInvalid rather than asserting.
    auto schema_result = Schema::create(std::move(columns));
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }

    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new ProjectPlanNode(
        schema_result.take(), std::move(child), std::move(expressions))));
}

} // namespace execution
