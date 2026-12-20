// src/planner/include/planner/physical_planner.h
#pragma once

#include "execution/plans/abstract_plan_node.h"
#include "planner/logical_plan.h"
#include "storage/common/result.h"

namespace planner {

// Turns a logical plan (normally one that went through optimizeLogical()) into the
// execution layer's plan nodes, ready for buildExecutor() / ExecutionEngine.
//
// Mapping:
//
//   Scan        SeqScanPlanNode
//   Filter      FilterPlanNode
//   Project     ProjectPlanNode
//   Join        NestedLoopJoinPlanNode   (a Cross join has a null predicate)
//   Insert      InsertPlanNode           (the VALUES form)
//   Update      UpdatePlanNode
//   Delete      DeletePlanNode
//   CreateTable CreateTablePlanNode
//
// What changes on the way down:
//
//   * Columns become positions. A logical column reference names a base-table column
//     (ColumnId); a physical one is an ordinal into its child's output schema. Each
//     expression is resolved against the output of the node it sits on, by finding the
//     column whose `source` is that ColumnId.
//   * Names become unique. A Schema cannot hold two columns of one name, but a join of
//     two tables that both have an `id` would. When the right side of a join would clash
//     with the left, a Project is put over it that renames just the clashing columns to
//     `qualifier.name` (or a numbered variant if that is taken or too long). Positions
//     are untouched. The user's own output names are never changed: a SELECT whose item
//     names clash (`SELECT id, id`) fails with SchemaInvalid, from ProjectPlanNode.
//   * Unary minus has no execution counterpart and becomes `x * -1`.
//
// Returns NULL (with an OK result) for a statement that has nothing to run: a CREATE
// TABLE IF NOT EXISTS of a table that is already there, or a DROP TABLE IF EXISTS of one
// that is not. The caller reports "0 rows affected".
//
// Fails with PlanInvalid for what execution cannot do yet: DISTINCT (no operator) and
// dropping an existing table (the catalog cannot drop). Any other error comes from a
// plan node's create(), e.g. SchemaInvalid for a duplicate output name.
storage::Result<execution::AbstractPlanNode::Ref> planPhysical(const LogicalPlan& plan);

} // namespace planner
