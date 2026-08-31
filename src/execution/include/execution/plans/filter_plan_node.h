// src/execution/include/execution/plans/filter_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plans/abstract_plan_node.h"

namespace execution {

// Keeps only the child's tuples for which `predicate` evaluates to true. A
// filter never changes a tuple's shape, so its output schema is a copy of its
// child's, and the RID is passed straight through -- which is what lets a
// SeqScan -> Filter -> Delete pipeline work.
class FilterPlanNode final : public AbstractPlanNode {
public:
    // Fails with PlanInvalid if child or predicate is null, and with TypeMismatch
    // if predicate->returnType() is not BOOLEAN.
    static storage::Result<AbstractPlanNode::Ref>
        create(AbstractPlanNode::Ref child, AbstractExpression::Ref predicate);

    PlanNodeType              type()      const override { return PlanNodeType::Filter; }
    const AbstractExpression* predicate() const { return predicate_.get(); }

private:
    FilterPlanNode(access_method::Schema output_schema, AbstractPlanNode::Ref child,
                   AbstractExpression::Ref predicate);

    AbstractExpression::Ref predicate_;
};

} // namespace execution
