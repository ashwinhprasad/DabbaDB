// src/planner/include/planner/logical_planner.h
#pragma once

#include "parser/ast.h"
#include "planner/binder.h"
#include "planner/bound_statement.h"
#include "planner/catalog_reader.h"
#include "planner/logical_plan.h"
#include "planner/plan_error.h"

namespace planner {

// Arranges a bound statement into a logical plan. It cannot fail: everything that can be
// wrong with a statement was already rejected by the Binder.
//
// Shapes produced:
//
//   SELECT   Distinct?( Project( Filter?( Join( ... Join( Scan, Scan ) ... ) ) ) )
//   INSERT   Insert                                   (a leaf: the rows are in the node)
//   UPDATE   Update( Filter?( Scan ) )
//   DELETE   Delete( Filter?( Scan ) )
//   CREATE   CreateTable                              (a leaf)
//   DROP     DropTable                                (a leaf)
//
// The plan is the literal reading of the SQL: the WHERE filter sits above all the joins,
// `FROM a, b, c` is ((a x b) x c), and a SELECT always has a Project even when it is
// the identity (`SELECT *`). Making it faster is a later rewrite pass's job, and having
// every SELECT share this one shape is what makes that pass simple.
LogicalPlanRef planLogical(BoundStatement bound);

// The whole front half of the pipeline: bind `statement` against `catalog`, then plan it.
PlanResult<LogicalPlanRef> planStatement(const parser::Statement& statement,
                                         CatalogReader&           catalog);

} // namespace planner
