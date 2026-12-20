// src/planner/src/plan_rewrite.h
//
// Helpers shared by the optimizer rules. Private to the planner library.
#pragma once

#include "planner/logical_plan.h"

#include <set>
#include <vector>

namespace planner {

// `node` rebuilt over `children`, with everything else (predicate, expressions, output
// names, assignments, ...) moved over from it. The node must not be used afterwards. A
// leaf is returned as it is. The children must have the same output columns the
// original ones had (as far as the node reads them).
LogicalPlanRef withChildren(LogicalPlanRef node, std::vector<LogicalPlanRef> children);

// `withChildren` for the one-child case.
LogicalPlanRef withChild(LogicalPlanRef node, LogicalPlanRef child);

// The base-table columns that `plan` outputs as straight copies.
std::set<ColumnId> outputIds(const LogicalPlan& plan);

// True if every id in `ids` is in `available`.
bool coveredBy(const std::set<ColumnId>& ids, const std::set<ColumnId>& available);

} // namespace planner
