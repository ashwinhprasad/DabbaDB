// src/planner/include/planner/bound_statement.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "catalog/system_catalog.h"
#include "planner/logical_expr.h"
#include "planner/logical_plan.h"

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace planner {

// What the Binder hands the logical planner: the parser's statement with every name
// resolved against the catalog and every expression type-checked, but not yet arranged
// into operators. Holding it as its own type is what keeps the two jobs apart: the
// Binder is the only code that can fail on semantic grounds, so the logical planner that
// consumes this cannot.

// One table named in FROM / JOIN (or the target of an UPDATE / DELETE).
struct BoundTable {
    catalog::TableInfo info;
    std::string        qualifier; // the alias if one was written, else the table name
    std::size_t        relation = 0; // position in the FROM list, from 0
};

struct BoundJoin {
    JoinType       type = JoinType::Inner;
    BoundTable     table;
    LogicalExprRef condition; // BOOLEAN; null for a Cross join
};

// One output column. `*` and `t.*` have already been expanded into one item per column.
struct BoundSelectItem {
    LogicalExprRef expr;
    std::string    name; // the alias, else the column's own name, else a generated "expr<N>"
};

struct BoundSelect {
    bool                         distinct = false;
    BoundTable                   from;
    std::vector<BoundJoin>       joins;
    LogicalExprRef               where; // BOOLEAN; null if absent
    std::vector<BoundSelectItem> items;

    // Set when the query has GROUP BY, an aggregate call or HAVING. Then `items` and
    // `having` no longer name base-table columns that are not keys: the binder has
    // rewritten every group key and aggregate into a reference to the Aggregate node's
    // output column (see groupKeyRef / aggregateRef), and `group_keys` / `aggregates`
    // are what that node computes. `group_keys` is empty for a keyless aggregate.
    bool                                 grouped = false;
    std::vector<LogicalExprRef>          group_keys;
    std::vector<LogicalAggregateCall>    aggregates;
    LogicalExprRef                       having; // BOOLEAN; null if absent
};

// Rows are constant-folded and coerced to the exact Value alternative of each column.
struct BoundInsert {
    catalog::TableInfo              table;
    std::vector<access_method::Row> rows;
};

struct BoundUpdate {
    BoundTable                     table;
    std::vector<LogicalAssignment> assignments;
    LogicalExprRef                 where; // null if absent
};

struct BoundDelete {
    BoundTable     table;
    LogicalExprRef where; // null if absent
};

struct BoundCreateTable {
    std::string                        table;
    bool                               if_not_exists = false;
    bool                               already_exists = false; // only ever true with if_not_exists
    std::vector<access_method::Column> columns;
};

struct BoundDropTable {
    std::string                       table;
    bool                              if_exists = false;
    std::optional<catalog::TableInfo> info; // empty when the table is absent (IF EXISTS only)
};

using BoundStatement = std::variant<BoundSelect, BoundInsert, BoundUpdate, BoundDelete,
                                    BoundCreateTable, BoundDropTable>;

} // namespace planner
