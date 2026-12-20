// src/planner/include/planner/logical_plan.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "catalog/system_catalog.h"
#include "planner/logical_expr.h"

#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace planner {

// The logical plan: WHAT a statement computes, as a tree of relational operators,
// with nothing yet said about HOW. Every name has been resolved and every expression
// type-checked by the Binder, so a node can be trusted without re-checking it.
//
// It stops short of the physical plan in two deliberate ways:
//   * It has no positions. A column is identified by the base-table column it reads
//     (ColumnId), not by an ordinal into a child's output, so rewrites (predicate
//     pushdown, join reordering) never have to renumber anything.
//   * It has no algorithms. A Join is "these two inputs under this condition"; the
//     physical planner picks nested loop, hash, ... A Scan is "this table", not
//     "a sequential scan".
//
// A node OWNS its children and its expressions; the tree is immutable once built.

// Name of the single column every DML and DDL node outputs. It matches
// execution::AFFECTED_ROWS_COLUMN; the planner does not depend on execution, so the
// two are kept in step by hand (and by the physical planner's tests).
inline constexpr const char* AFFECTED_ROWS_COLUMN = "affected_rows";

// One column of a node's output.
struct LogicalColumn {
    std::string               qualifier; // table name or alias; empty for a computed column
    std::string               name;
    access_method::ColumnType type;
    uint32_t                  length = 0; // CHAR/VARCHAR width; 0 for other types

    // The base-table column this is a straight copy of, if it is one. A Project over
    // `a + 1` produces a column with no source.
    std::optional<ColumnId> source;
};

enum class LogicalPlanKind {
    Scan, Filter, Project, Join, Distinct, Sort, Aggregate,
    Insert, Update, Delete, CreateTable, DropTable,
};

class LogicalPlan {
public:
    using Ref = std::unique_ptr<LogicalPlan>;

    virtual ~LogicalPlan() = default;

    LogicalPlan(const LogicalPlan&)            = delete;
    LogicalPlan& operator=(const LogicalPlan&) = delete;

    const LogicalPlanKind kind;

    const std::vector<LogicalColumn>& output() const { return output_; }

    std::size_t childCount() const { return children_.size(); }

    // Precondition: index < childCount().
    const LogicalPlan* childAt(std::size_t index) const { return children_[index].get(); }

    // Hands the children to the caller, for a rewrite that rebuilds the node over new
    // ones. The node is left hollow (its output no longer matches its children), so the
    // caller must discard it.
    std::vector<Ref> releaseChildren() { return std::move(children_); }

protected:
    LogicalPlan(LogicalPlanKind k, std::vector<LogicalColumn> output, std::vector<Ref> children)
        : kind(k), output_(std::move(output)), children_(std::move(children)) {}

    // The next two build the output from the children BEFORE they are moved into the
    // node. They exist because `Base(kind, child->output(), childList(std::move(child)))`
    // would be a bug: argument evaluation order is unspecified, so the move may happen
    // first and leave `child` null.

    // A node whose output is its only child's output (Filter, Distinct).
    LogicalPlan(LogicalPlanKind k, Ref child)
        : kind(k), output_(child->output()), children_(childList(std::move(child))) {}

    // A node whose output is the left child's columns followed by the right's (Join).
    LogicalPlan(LogicalPlanKind k, Ref left, Ref right) : kind(k), output_(left->output()) {
        output_.insert(output_.end(), right->output().begin(), right->output().end());
        children_ = childList(std::move(left), std::move(right));
    }

    static std::vector<Ref> childList(Ref child) {
        std::vector<Ref> children;
        children.push_back(std::move(child));
        return children;
    }

    static std::vector<Ref> childList(Ref left, Ref right) {
        std::vector<Ref> children;
        children.push_back(std::move(left));
        children.push_back(std::move(right));
        return children;
    }

private:
    std::vector<LogicalColumn> output_;
    std::vector<Ref>           children_;
};

using LogicalPlanRef = LogicalPlan::Ref;

// Downcasts `plan` to T, or returns nullptr if it is some other kind of node.
template <typename T>
const T* planAs(const LogicalPlan& plan) {
    return plan.kind == T::KIND ? static_cast<const T*>(&plan) : nullptr;
}

// Reads every row of one table. `relation` is the table's position in the statement's
// FROM list; `qualifier` is the name its columns are visible under (the alias, if any).
class LogicalScan final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Scan;

    LogicalScan(catalog::TableInfo table_info, std::size_t relation_index, std::string qual);

    catalog::TableInfo table;
    std::size_t        relation;
    std::string        qualifier;
};

// Keeps the child's rows for which `predicate` (always BOOLEAN) holds. Output is the
// child's.
class LogicalFilter final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Filter;

    LogicalFilter(LogicalPlanRef child, LogicalExprRef pred);

    LogicalExprRef predicate;
};

// One output column per expression. `names[i]` names column i.
class LogicalProject final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Project;

    LogicalProject(LogicalPlanRef child, std::vector<LogicalExprRef> exprs,
                   std::vector<std::string> names);

    std::vector<LogicalExprRef> expressions;
};

enum class JoinType { Inner, Cross };

// Combines two inputs: the left's columns, then the right's. An Inner join keeps the
// pairs satisfying `condition`; a Cross join (condition == nullptr) keeps every pair.
// `FROM a, b, c` becomes ((a x b) x c): joins nest to the left, in the order written.
class LogicalJoin final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Join;

    LogicalJoin(JoinType t, LogicalPlanRef left, LogicalPlanRef right, LogicalExprRef cond);

    JoinType       type;
    LogicalExprRef condition; // null for a Cross join
};

// Removes duplicate rows from the child's output. Output is the child's.
class LogicalDistinct final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Distinct;

    explicit LogicalDistinct(LogicalPlanRef child);
};

// One ORDER BY item.
struct LogicalSortKey {
    LogicalExprRef expression;
    bool           ascending = true;
};

// Orders the child's rows by `keys`, the first being the most significant. Output is the
// child's. The sort is stable. The first pipeline-breaking operator: nothing leaves it
// until the whole child has been read.
class LogicalSort final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Sort;

    LogicalSort(LogicalPlanRef child, std::vector<LogicalSortKey> sort_keys);

    std::vector<LogicalSortKey> keys;
};

enum class AggregateFunc { CountStar, Count, Sum, Min, Max, Avg };

// "count" for both CountStar and Count, "sum", ... (lower case, as plans print them).
const char* aggregateFuncName(AggregateFunc func);

// One aggregate of a LogicalAggregate. `arg` is null for CountStar and non-null for
// every other function.
struct LogicalAggregateCall {
    AggregateFunc  func = AggregateFunc::CountStar;
    LogicalExprRef arg;
};

// The `relation` of the synthetic ColumnId that names an Aggregate's computed output
// columns (a key that is not a plain column, and every aggregate). No table has this
// relation, so such a column can never be confused with a base-table one.
inline constexpr std::size_t GROUPED_RELATION = std::numeric_limits<std::size_t>::max();

// The type an aggregate evaluates to (`arg` is null for CountStar):
//   COUNT          INT64
//   SUM            INT64 for an INT32/INT64 argument, DOUBLE for a DOUBLE one
//   AVG            DOUBLE
//   MIN, MAX       the argument's own type and length
// These must agree with execution::GroupByPlanNode's output schema.
struct AggregateType {
    access_method::ColumnType type;
    uint32_t                  length = 0;
};
AggregateType aggregateResultType(AggregateFunc func, const LogicalExpr* arg);

// The output names of an Aggregate's computed columns, and the reference to the
// column the key at `index` / aggregate at `index` becomes. A key that is a plain
// column keeps its own ColumnId, qualifier and name; anything else is addressed by a
// synthetic ColumnId{GROUPED_RELATION, position in the output}.
std::string groupKeyName(std::size_t index);
std::string aggregateName(std::size_t index);
LogicalExprRef groupKeyRef(const LogicalExpr& key, std::size_t index);
LogicalExprRef aggregateRef(const LogicalAggregateCall& call, std::size_t key_count,
                            std::size_t index);

// GROUP BY, and aggregates with or without it. Output: one column per key, then one per
// aggregate. With no keys the whole input is a single group and exactly one row comes
// out (SELECT COUNT(*) FROM t); with keys, an empty input gives no rows.
class LogicalAggregate final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Aggregate;

    LogicalAggregate(LogicalPlanRef child, std::vector<LogicalExprRef> group_keys,
                     std::vector<LogicalAggregateCall> calls);

    std::vector<LogicalExprRef>       keys;
    std::vector<LogicalAggregateCall> aggregates;
};

// All DML and DDL nodes output one INT64 column, AFFECTED_ROWS_COLUMN.
std::vector<LogicalColumn> affectedRowsOutput();

// INSERT ... VALUES. The rows are already constant-folded and coerced to the exact
// Value alternative each column stores (an INT32 column holds an int32_t, a DOUBLE column
// a double), so they can be handed to storage as they are. A leaf: nothing is read.
class LogicalInsert final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Insert;

    LogicalInsert(catalog::TableInfo table_info, std::vector<access_method::Row> row_list);

    catalog::TableInfo              table;
    std::vector<access_method::Row> rows;
};

// `SET column = expression`, `column_index` being the column's ordinal in the table.
// The expression is evaluated against the row being updated; its value is coerced to
// the column's type when the row is written.
struct LogicalAssignment {
    std::size_t    column_index;
    LogicalExprRef expression;
};

// Rewrites every row its child produces (a Scan, optionally under a Filter; never a
// Project, as the rows must still be addressable).
class LogicalUpdate final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Update;

    LogicalUpdate(catalog::TableInfo table_info, LogicalPlanRef child,
                  std::vector<LogicalAssignment> assignment_list);

    catalog::TableInfo             table;
    std::vector<LogicalAssignment> assignments;
};

// Deletes every row its child produces; same child shape as LogicalUpdate.
class LogicalDelete final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::Delete;

    LogicalDelete(catalog::TableInfo table_info, LogicalPlanRef child);

    catalog::TableInfo table;
};

// `no_op` is set when the planner found the table already there and the statement said
// IF NOT EXISTS: running it must change nothing. The column list has already been
// accepted by Schema::create, so the physical planner can rebuild the Schema safely.
class LogicalCreateTable final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::CreateTable;

    LogicalCreateTable(std::string name, std::vector<access_method::Column> column_list,
                       bool if_not_exists_flag, bool no_op_flag);

    std::string                        table_name;
    std::vector<access_method::Column> columns;
    bool                               if_not_exists;
    bool                               no_op;
};

// `no_op` is set when the table is absent and the statement said IF EXISTS. For an
// existing table, `table` is its catalog entry.
class LogicalDropTable final : public LogicalPlan {
public:
    static constexpr LogicalPlanKind KIND = LogicalPlanKind::DropTable;

    LogicalDropTable(std::string name, std::optional<catalog::TableInfo> table_info,
                     bool if_exists_flag);

    std::string                        table_name;
    std::optional<catalog::TableInfo>  table;
    bool                               if_exists;
    bool                               no_op;
};

// A compact S-expression of the whole plan, for logs and for asserting on a tree with
// one string compare in tests. Not SQL, not meant to be parsed. Examples:
//
//   SELECT id FROM users WHERE id > 1
//     (project (users.id) (filter (> users.id 1) (scan users)))
//   SELECT a.id AS x FROM users a CROSS JOIN users b
//     (project ((as a.id x)) (cross-join (scan users a) (scan users b)))
//   (sort ((users.id asc) (users.name desc)) (scan users))
//   SELECT dept, COUNT(*) FROM emp GROUP BY dept
//     (project (emp.dept (as agg0 expr2)) (aggregate (keys emp.dept) (aggs (count *)) (scan emp)))
//   DELETE FROM users WHERE id = 1
//     (delete users (filter (= users.id 1) (scan users)))
//
// A Project item is printed bare when its output name is the column's own, and as
// `(as expr name)` otherwise.
std::string toString(const LogicalPlan& plan);

} // namespace planner
