// src/execution/src/filter_plan_node.cpp
#include "execution/plans/filter_plan_node.h"

#include "execution/value_compare.h"

#include <vector>

namespace execution {

using access_method::ColumnType;
using access_method::Schema;
using storage::Error;
using storage::Result;

FilterPlanNode::FilterPlanNode(Schema output_schema, AbstractPlanNode::Ref child,
                               AbstractExpression::Ref predicate)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      predicate_(std::move(predicate)) {}

Result<AbstractPlanNode::Ref> FilterPlanNode::create(AbstractPlanNode::Ref   child,
                                                     AbstractExpression::Ref predicate) {
    if (child == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A filter needs a child plan node"));
    }
    if (predicate == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A filter needs a predicate"));
    }
    if (predicate->returnType() != ColumnType::BOOLEAN) {
        return Result<AbstractPlanNode::Ref>::err(Error::typeMismatch(
            "A filter predicate must be BOOLEAN, not " + typeNameOf(predicate->returnType())));
    }

    Schema output_schema = child->outputSchema();
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new FilterPlanNode(
        std::move(output_schema), std::move(child), std::move(predicate))));
}

} // namespace execution
