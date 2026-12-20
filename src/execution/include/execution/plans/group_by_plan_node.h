// src/execution/include/execution/plans/group_by_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plans/abstract_plan_node.h"
#include "execution/plans/sort_plan_node.h"

#include <cstddef>
#include <string>
#include <vector>

namespace execution {

enum class AggregateKind { CountStar, Count, Sum, Min, Max, Avg };

// One GROUP BY key: an expression over the child's tuples, and the name of the
// output column it becomes.
struct GroupKey {
    AbstractExpression::Ref expression;
    std::string             name;
};

// One aggregate column of the output. `argument` is null for CountStar and
// non-null for every other kind.
struct AggregateSpec {
    AggregateKind           kind = AggregateKind::CountStar;
    AbstractExpression::Ref argument;
    std::string             name;
};

// Groups the child's tuples by `keys` and computes `aggregates` per group. The
// output has one column per key followed by one per aggregate, and one tuple per
// group, in ascending key order.
//
// SORT-BASED. When there are keys, create() wraps the child in a SortPlanNode on
// those keys (cloned, ascending), so the plan tree is GroupBy(Sort(child)) and the
// executor only ever has to watch for the key to change. All spilling to disk is the
// SortExecutor's. `run_size` and `merge_fan_in` are handed to that sort.
//
// With NO keys (`SELECT COUNT(*) FROM t`) there is nothing to sort: the whole child
// is one group, and exactly one tuple is produced.
//
// Result types:
//   COUNT(*), COUNT(x)  INT64
//   SUM(x)              INT64 for an INT32/INT64 x, DOUBLE for a DOUBLE x
//   AVG(x)              DOUBLE
//   MIN(x), MAX(x)      x's own type and length (any type)
// SUM and AVG need a numeric argument. The engine has no NULLs, so COUNT(x) always
// equals COUNT(*).
//
// A grouped tuple has no storage identity, so the RID is cleared.
class GroupByPlanNode final : public AbstractPlanNode {
public:
    // Fails with PlanInvalid if child is null, keys and aggregates are both empty,
    // any expression is null, an aggregate's argument is missing (or present for
    // COUNT(*)), or run_size < 1 or merge_fan_in < 2; with TypeMismatch for a
    // non-numeric SUM/AVG argument; and with SchemaInvalid if the output names
    // clash or are oversized.
    static storage::Result<AbstractPlanNode::Ref>
        create(AbstractPlanNode::Ref child, std::vector<GroupKey> keys,
               std::vector<AggregateSpec> aggregates,
               std::size_t run_size     = SortPlanNode::DEFAULT_RUN_SIZE,
               std::size_t merge_fan_in = SortPlanNode::DEFAULT_MERGE_FAN_IN);

    PlanNodeType type() const override { return PlanNodeType::GroupBy; }

    const std::vector<GroupKey>&      keys()       const { return keys_; }
    const std::vector<AggregateSpec>& aggregates() const { return aggregates_; }

private:
    GroupByPlanNode(access_method::Schema output_schema, AbstractPlanNode::Ref child,
                    std::vector<GroupKey> keys, std::vector<AggregateSpec> aggregates);

    std::vector<GroupKey>      keys_;
    std::vector<AggregateSpec> aggregates_;
};

} // namespace execution
