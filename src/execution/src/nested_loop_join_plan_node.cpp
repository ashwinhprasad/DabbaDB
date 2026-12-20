// src/execution/src/nested_loop_join_plan_node.cpp
#include "execution/plans/nested_loop_join_plan_node.h"

#include "execution/value_compare.h"

#include <vector>

namespace execution {

using access_method::Column;
using access_method::ColumnType;
using access_method::Schema;
using storage::Error;
using storage::Result;

NestedLoopJoinPlanNode::NestedLoopJoinPlanNode(Schema output_schema, AbstractPlanNode::Ref left,
                                               AbstractPlanNode::Ref right,
                                               AbstractExpression::Ref predicate,
                                               std::size_t block_size)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(left), std::move(right))),
      predicate_(std::move(predicate)), block_size_(block_size) {}

Result<Schema> NestedLoopJoinPlanNode::joinSchema(const Schema& left, const Schema& right) {
    std::vector<Column> columns;
    columns.reserve(left.columnCount() + right.columnCount());
    columns.insert(columns.end(), left.columns().begin(), left.columns().end());
    columns.insert(columns.end(), right.columns().begin(), right.columns().end());
    return Schema::create(std::move(columns));
}

Result<AbstractPlanNode::Ref> NestedLoopJoinPlanNode::create(AbstractPlanNode::Ref   left,
                                                             AbstractPlanNode::Ref   right,
                                                             AbstractExpression::Ref predicate,
                                                             std::size_t             block_size) {
    if (left == nullptr || right == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A join needs a left and a right child plan node"));
    }
    if (block_size == 0) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A join's block size must be at least 1"));
    }
    if (predicate != nullptr && predicate->returnType() != ColumnType::BOOLEAN) {
        return Result<AbstractPlanNode::Ref>::err(Error::typeMismatch(
            "A join predicate must be BOOLEAN, not " + typeNameOf(predicate->returnType())));
    }

    auto schema_result = joinSchema(left->outputSchema(), right->outputSchema());
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }

    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new NestedLoopJoinPlanNode(
        schema_result.take(), std::move(left), std::move(right), std::move(predicate),
        block_size)));
}

} // namespace execution
