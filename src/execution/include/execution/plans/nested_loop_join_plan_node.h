// src/execution/include/execution/plans/nested_loop_join_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plans/abstract_plan_node.h"

#include <cstddef>

namespace execution {

// Inner join of two children by block nested loop. Child 0 is the outer (left)
// input, child 1 the inner (right) input.
//
// The output schema is the left columns followed by the right columns, so the
// predicate is bound against that combined schema -- build it with joinSchema()
// before constructing the predicate's ColumnValueExpressions. A null predicate
// makes this a cross join.
//
// Column names must be unique across both sides, because Schema requires it.
// Callers with a clash (including a self-join) put a Project with aliases
// beneath one side.
//
// A joined tuple has no storage identity, so its RID is cleared and a Delete or
// Update cannot sit above a join.
class NestedLoopJoinPlanNode final : public AbstractPlanNode {
public:
    static constexpr std::size_t DEFAULT_BLOCK_SIZE = 128;

    // The schema this node will output: left's columns, then right's. Fails with
    // SchemaInvalid if the two sides share a column name.
    static storage::Result<access_method::Schema>
        joinSchema(const access_method::Schema& left, const access_method::Schema& right);

    // Fails with PlanInvalid if either child is null or block_size is 0, with
    // TypeMismatch if a non-null predicate is not BOOLEAN, and with SchemaInvalid
    // if the column names clash.
    static storage::Result<AbstractPlanNode::Ref>
        create(AbstractPlanNode::Ref left, AbstractPlanNode::Ref right,
               AbstractExpression::Ref predicate, std::size_t block_size = DEFAULT_BLOCK_SIZE);

    PlanNodeType type() const override { return PlanNodeType::NestedLoopJoin; }

    // May be null, meaning every pair matches.
    const AbstractExpression* predicate() const { return predicate_.get(); }

    // How many outer tuples are buffered per scan of the inner child.
    std::size_t blockSize() const { return block_size_; }

private:
    NestedLoopJoinPlanNode(access_method::Schema output_schema, AbstractPlanNode::Ref left,
                           AbstractPlanNode::Ref right, AbstractExpression::Ref predicate,
                           std::size_t block_size);

    AbstractExpression::Ref predicate_;
    std::size_t             block_size_;
};

} // namespace execution
