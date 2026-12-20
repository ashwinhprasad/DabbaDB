// src/planner/include/planner/binder.h
#pragma once

#include "parser/ast.h"
#include "planner/bound_statement.h"
#include "planner/catalog_reader.h"
#include "planner/plan_error.h"

namespace planner {

// The semantic resolver. It takes the parser's syntax tree, which records only what was
// written, and decides what it MEANS against the catalog:
//
//   * every table exists, and every table / alias in one FROM is distinct;
//   * every column reference names exactly one column in scope (an alias hides the real
//     table name, as in SQL; ambiguity is an error, never a guess);
//   * `*` and `t.*` are expanded into the columns they stand for;
//   * every expression is type-checked, and every literal given its type: an integer that
//     fits in 32 bits is INT32, else INT64;
//   * INSERT values and UPDATE assignments fit the column they are stored in.
//
// Type rules. Arithmetic needs numeric operands. AND / OR / NOT need BOOLEAN. A comparison
// needs both sides in the same category (numeric, boolean or string); numeric types mix
// freely. WHERE and ON must be BOOLEAN. Storing a value in a column needs the same
// category, and additionally refuses the conversions that would lose data silently in
// the executor: DOUBLE into an integer column, and a non-constant INT64 into an INT32
// column. A CONSTANT INT64 is allowed if its value fits; a string constant if it fits the
// column's width.
//
// INSERT ... VALUES expressions must be constants (there is no row for a column to
// refer to). They are evaluated here, so `VALUES (1 + 2, 'a')` becomes the row (3, 'a'),
// and `VALUES (1 / 0)` is an error at plan time. UPDATE assignments that are constants
// are folded the same way; others are only type-checked.
//
// The binder reads the catalog through CatalogReader, once per distinct table per
// bind() call (a catalog lookup is a full scan). The Binder itself keeps no state between
// calls, so one instance can bind any number of statements.
//
// Not checked here, because they are about the physical table rather than the query:
// whether a new table's name is usable as a file name, and whether an output column
// name fits Schema's limits. The physical planner's create() factories report those.
class Binder {
public:
    explicit Binder(CatalogReader& catalog) : catalog_(&catalog) {}

    PlanResult<BoundStatement> bind(const parser::Statement& statement);

private:
    CatalogReader* catalog_;
};

} // namespace planner
