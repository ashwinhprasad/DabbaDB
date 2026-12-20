// src/execution/include/execution/plans/sort_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plans/abstract_plan_node.h"

#include <cstddef>
#include <vector>

namespace execution {

// One ORDER BY item: an expression evaluated against the child's tuples, and a
// direction.
struct SortKey {
    AbstractExpression::Ref expression;
    bool                    ascending = true;
};

// Orders the child's tuples by `keys` (the first key is the most significant).
// Equal tuples keep their child order, i.e. the sort is stable.
//
// A sort never changes a tuple's shape, so its output schema is a copy of its
// child's and the RID is passed through.
//
// The sort is external (see SortExecutor): `run_size` is the number of tuples held
// in memory at once, and `merge_fan_in` is the number of runs merged per pass (K).
// Both are counted in tuples, like NestedLoopJoinPlanNode's block size, because
// executors see tuples, not bytes.
class SortPlanNode final : public AbstractPlanNode {
public:
    static constexpr std::size_t DEFAULT_RUN_SIZE     = 1024;
    static constexpr std::size_t DEFAULT_MERGE_FAN_IN = 8;

    // Fails with PlanInvalid if child is null, keys is empty, any key expression is
    // null, run_size < 1, or merge_fan_in < 2.
    static storage::Result<AbstractPlanNode::Ref>
        create(AbstractPlanNode::Ref child, std::vector<SortKey> keys,
               std::size_t run_size     = DEFAULT_RUN_SIZE,
               std::size_t merge_fan_in = DEFAULT_MERGE_FAN_IN);

    PlanNodeType type() const override { return PlanNodeType::Sort; }

    const std::vector<SortKey>& keys()        const { return keys_; }
    std::size_t                 runSize()     const { return run_size_; }
    std::size_t                 mergeFanIn()  const { return merge_fan_in_; }

private:
    SortPlanNode(access_method::Schema output_schema, AbstractPlanNode::Ref child,
                 std::vector<SortKey> keys, std::size_t run_size, std::size_t merge_fan_in);

    std::vector<SortKey> keys_;
    std::size_t          run_size_;
    std::size_t          merge_fan_in_;
};

} // namespace execution
