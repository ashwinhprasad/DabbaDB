// src/execution/include/execution/plans/project_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plans/abstract_plan_node.h"

#include <string>
#include <vector>

namespace execution {

// Evaluates one expression per output column against each input tuple.
//
// This is the only node whose output schema does not already exist somewhere: it
// is BUILT here, one Column{alias, expr->returnType(), expr->returnLength()} per
// expression. It is therefore the only node whose create() can fail on schema
// grounds, when the aliases are duplicated or oversized.
//
// A projected tuple has no storage identity, so ProjectExecutor clears the RID.
// A Delete or Update consequently cannot sit above a Project.
class ProjectPlanNode final : public AbstractPlanNode {
public:
    // Fails with PlanInvalid if child is null, any expression is null, the
    // expression list is empty, or expressions.size() != aliases.size(); and with
    // SchemaInvalid if the resulting column list is not a valid schema.
    static storage::Result<AbstractPlanNode::Ref>
        create(AbstractPlanNode::Ref                child,
               std::vector<AbstractExpression::Ref> expressions,
               std::vector<std::string>             aliases);

    PlanNodeType type() const override { return PlanNodeType::Project; }

    const std::vector<AbstractExpression::Ref>& expressions() const { return expressions_; }

private:
    ProjectPlanNode(access_method::Schema output_schema, AbstractPlanNode::Ref child,
                    std::vector<AbstractExpression::Ref> expressions);

    std::vector<AbstractExpression::Ref> expressions_;
};

} // namespace execution
