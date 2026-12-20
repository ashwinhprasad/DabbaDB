// src/planner/src/logical_plan.cpp
#include "planner/logical_plan.h"

#include "parser/ast.h"

#include <cassert>

namespace planner {

using access_method::Column;
using access_method::ColumnType;

namespace {

std::vector<LogicalColumn> tableColumns(const catalog::TableInfo& table, std::size_t relation,
                                        const std::string& qualifier) {
    std::vector<LogicalColumn> columns;
    columns.reserve(table.columns.size());
    for (std::size_t ordinal = 0; ordinal < table.columns.size(); ++ordinal) {
        const catalog::ColumnInfo& info = table.columns[ordinal];
        columns.push_back(LogicalColumn{qualifier, info.name, info.type, info.length,
                                        ColumnId{relation, ordinal}});
    }
    return columns;
}

} // namespace

std::vector<LogicalColumn> affectedRowsOutput() {
    return {LogicalColumn{"", AFFECTED_ROWS_COLUMN, ColumnType::INT64, 0, std::nullopt}};
}

LogicalScan::LogicalScan(catalog::TableInfo table_info, std::size_t relation_index,
                         std::string qual)
    : LogicalPlan(KIND, tableColumns(table_info, relation_index, qual), {}),
      table(std::move(table_info)), relation(relation_index), qualifier(std::move(qual)) {}

LogicalFilter::LogicalFilter(LogicalPlanRef child, LogicalExprRef pred)
    : LogicalPlan(KIND, std::move(child)),
      predicate(std::move(pred)) {}

namespace {

std::vector<LogicalColumn> projectOutput(const std::vector<LogicalExprRef>& exprs,
                                         const std::vector<std::string>&    names) {
    assert(exprs.size() == names.size());
    std::vector<LogicalColumn> columns;
    columns.reserve(exprs.size());
    for (std::size_t i = 0; i < exprs.size(); ++i) {
        LogicalColumn column{"", names[i], exprs[i]->type, exprs[i]->length, std::nullopt};
        if (const auto* ref = exprAs<LogicalColumnRef>(*exprs[i])) {
            column.qualifier = ref->qualifier;
            column.source    = ref->id;
        }
        columns.push_back(std::move(column));
    }
    return columns;
}

} // namespace

LogicalProject::LogicalProject(LogicalPlanRef child, std::vector<LogicalExprRef> exprs,
                               std::vector<std::string> names)
    : LogicalPlan(KIND, projectOutput(exprs, names), childList(std::move(child))),
      expressions(std::move(exprs)) {}

LogicalJoin::LogicalJoin(JoinType t, LogicalPlanRef left, LogicalPlanRef right,
                         LogicalExprRef cond)
    : LogicalPlan(KIND, std::move(left), std::move(right)),
      type(t), condition(std::move(cond)) {}

LogicalDistinct::LogicalDistinct(LogicalPlanRef child)
    : LogicalPlan(KIND, std::move(child)) {}

LogicalSort::LogicalSort(LogicalPlanRef child, std::vector<LogicalSortKey> sort_keys)
    : LogicalPlan(KIND, std::move(child)), keys(std::move(sort_keys)) {}

const char* aggregateFuncName(AggregateFunc func) {
    switch (func) {
        case AggregateFunc::CountStar:
        case AggregateFunc::Count: return "count";
        case AggregateFunc::Sum:   return "sum";
        case AggregateFunc::Min:   return "min";
        case AggregateFunc::Max:   return "max";
        case AggregateFunc::Avg:   return "avg";
    }
    return "?";
}

AggregateType aggregateResultType(AggregateFunc func, const LogicalExpr* arg) {
    switch (func) {
        case AggregateFunc::CountStar:
        case AggregateFunc::Count:
            return {ColumnType::INT64, 0};
        case AggregateFunc::Avg:
            return {ColumnType::DOUBLE, 0};
        case AggregateFunc::Sum:
            return {arg->type == ColumnType::DOUBLE ? ColumnType::DOUBLE : ColumnType::INT64, 0};
        case AggregateFunc::Min:
        case AggregateFunc::Max:
            return {arg->type, arg->length};
    }
    return {ColumnType::INT64, 0};
}

std::string groupKeyName(std::size_t index) { return "key" + std::to_string(index); }
std::string aggregateName(std::size_t index) { return "agg" + std::to_string(index); }

LogicalExprRef groupKeyRef(const LogicalExpr& key, std::size_t index) {
    if (const auto* ref = exprAs<LogicalColumnRef>(key)) {
        return std::make_unique<LogicalColumnRef>(ref->id, ref->qualifier, ref->name, ref->type,
                                                  ref->length);
    }
    return std::make_unique<LogicalColumnRef>(ColumnId{GROUPED_RELATION, index}, "",
                                              groupKeyName(index), key.type, key.length);
}

LogicalExprRef aggregateRef(const LogicalAggregateCall& call, std::size_t key_count,
                            std::size_t index) {
    const AggregateType type = aggregateResultType(call.func, call.arg.get());
    return std::make_unique<LogicalColumnRef>(ColumnId{GROUPED_RELATION, key_count + index}, "",
                                              aggregateName(index), type.type, type.length);
}

namespace {

std::vector<LogicalColumn> aggregateOutput(const std::vector<LogicalExprRef>& keys,
                                           const std::vector<LogicalAggregateCall>& calls) {
    std::vector<LogicalColumn> columns;
    columns.reserve(keys.size() + calls.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto ref = groupKeyRef(*keys[i], i);
        const auto& column = static_cast<const LogicalColumnRef&>(*ref);
        columns.push_back(LogicalColumn{column.qualifier, column.name, column.type, column.length,
                                        column.id});
    }
    for (std::size_t j = 0; j < calls.size(); ++j) {
        const auto ref = aggregateRef(calls[j], keys.size(), j);
        const auto& column = static_cast<const LogicalColumnRef&>(*ref);
        columns.push_back(LogicalColumn{column.qualifier, column.name, column.type, column.length,
                                        column.id});
    }
    return columns;
}

} // namespace

LogicalAggregate::LogicalAggregate(LogicalPlanRef child, std::vector<LogicalExprRef> group_keys,
                                   std::vector<LogicalAggregateCall> calls)
    : LogicalPlan(KIND, aggregateOutput(group_keys, calls), childList(std::move(child))),
      keys(std::move(group_keys)), aggregates(std::move(calls)) {}

LogicalInsert::LogicalInsert(catalog::TableInfo table_info, std::vector<access_method::Row> row_list)
    : LogicalPlan(KIND, affectedRowsOutput(), {}),
      table(std::move(table_info)), rows(std::move(row_list)) {}

LogicalUpdate::LogicalUpdate(catalog::TableInfo table_info, LogicalPlanRef child,
                             std::vector<LogicalAssignment> assignment_list)
    : LogicalPlan(KIND, affectedRowsOutput(), childList(std::move(child))),
      table(std::move(table_info)), assignments(std::move(assignment_list)) {}

LogicalDelete::LogicalDelete(catalog::TableInfo table_info, LogicalPlanRef child)
    : LogicalPlan(KIND, affectedRowsOutput(), childList(std::move(child))),
      table(std::move(table_info)) {}

LogicalCreateTable::LogicalCreateTable(std::string name, std::vector<Column> column_list,
                                       bool if_not_exists_flag, bool no_op_flag)
    : LogicalPlan(KIND, affectedRowsOutput(), {}),
      table_name(std::move(name)), columns(std::move(column_list)),
      if_not_exists(if_not_exists_flag), no_op(no_op_flag) {}

LogicalDropTable::LogicalDropTable(std::string name, std::optional<catalog::TableInfo> table_info,
                                   bool if_exists_flag)
    : LogicalPlan(KIND, affectedRowsOutput(), {}),
      table_name(std::move(name)), table(std::move(table_info)), if_exists(if_exists_flag),
      no_op(!table.has_value()) {}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

namespace {

std::string render(const LogicalPlan& plan);

std::string renderProjectItem(const LogicalProject& project, std::size_t index) {
    const LogicalExpr& expr = *project.expressions[index];
    const std::string& name = project.output()[index].name;
    std::string        text = toString(expr);
    const auto*        ref  = exprAs<LogicalColumnRef>(expr);
    if (ref != nullptr && ref->name == name) {
        return text;
    }
    return "(as " + text + " " + name + ")";
}

std::string renderColumnDef(const Column& column) {
    std::string out = "(" + column.name + " " + parser::columnTypeName(column.type);
    if (column.type == ColumnType::CHAR || column.type == ColumnType::VARCHAR) {
        out += " " + std::to_string(column.length);
    }
    return out + ")";
}

std::string render(const LogicalPlan& plan) {
    switch (plan.kind) {
        case LogicalPlanKind::Scan: {
            const auto& scan = static_cast<const LogicalScan&>(plan);
            std::string out  = "(scan " + scan.table.table_name;
            if (scan.qualifier != scan.table.table_name) {
                out += " " + scan.qualifier;
            }
            return out + ")";
        }
        case LogicalPlanKind::Filter: {
            const auto& filter = static_cast<const LogicalFilter&>(plan);
            return "(filter " + toString(*filter.predicate) + " " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::Project: {
            const auto& project = static_cast<const LogicalProject&>(plan);
            std::string out     = "(project (";
            for (std::size_t i = 0; i < project.expressions.size(); ++i) {
                out += (i == 0 ? "" : " ") + renderProjectItem(project, i);
            }
            return out + ") " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::Join: {
            const auto& join = static_cast<const LogicalJoin&>(plan);
            std::string out  = join.type == JoinType::Cross
                                   ? "(cross-join "
                                   : "(join " + toString(*join.condition) + " ";
            return out + render(*plan.childAt(0)) + " " + render(*plan.childAt(1)) + ")";
        }
        case LogicalPlanKind::Distinct:
            return "(distinct " + render(*plan.childAt(0)) + ")";
        case LogicalPlanKind::Sort: {
            const auto& sort = static_cast<const LogicalSort&>(plan);
            std::string out  = "(sort (";
            for (std::size_t i = 0; i < sort.keys.size(); ++i) {
                out += (i == 0 ? "" : " ") + std::string("(") + toString(*sort.keys[i].expression)
                       + (sort.keys[i].ascending ? " asc)" : " desc)");
            }
            return out + ") " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::Aggregate: {
            const auto& aggregate = static_cast<const LogicalAggregate&>(plan);
            std::string out = "(aggregate (keys";
            for (const LogicalExprRef& key : aggregate.keys) {
                out += " " + toString(*key);
            }
            out += ") (aggs";
            for (const LogicalAggregateCall& call : aggregate.aggregates) {
                out += std::string(" (") + aggregateFuncName(call.func) + " " +
                       (call.arg ? toString(*call.arg) : "*") + ")";
            }
            return out + ") " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::Insert: {
            const auto& insert = static_cast<const LogicalInsert&>(plan);
            std::string out    = "(insert " + insert.table.table_name;
            for (const access_method::Row& row : insert.rows) {
                out += " (row";
                for (const access_method::Value& value : row.values()) {
                    out += " " + valueToString(value);
                }
                out += ")";
            }
            return out + ")";
        }
        case LogicalPlanKind::Update: {
            const auto& update = static_cast<const LogicalUpdate&>(plan);
            std::string out    = "(update " + update.table.table_name;
            for (const LogicalAssignment& a : update.assignments) {
                out += " (set " + update.table.columns[a.column_index].name + " " +
                       toString(*a.expression) + ")";
            }
            return out + " " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::Delete: {
            const auto& del = static_cast<const LogicalDelete&>(plan);
            return "(delete " + del.table.table_name + " " + render(*plan.childAt(0)) + ")";
        }
        case LogicalPlanKind::CreateTable: {
            const auto& create = static_cast<const LogicalCreateTable&>(plan);
            std::string out    = "(create-table ";
            out += create.if_not_exists ? "if-not-exists " : "";
            out += create.no_op ? "no-op " : "";
            out += create.table_name;
            for (const Column& column : create.columns) {
                out += " " + renderColumnDef(column);
            }
            return out + ")";
        }
        case LogicalPlanKind::DropTable: {
            const auto& drop = static_cast<const LogicalDropTable&>(plan);
            std::string out  = "(drop-table ";
            out += drop.if_exists ? "if-exists " : "";
            out += drop.no_op ? "no-op " : "";
            return out + drop.table_name + ")";
        }
    }
    return "?";
}

} // namespace

std::string toString(const LogicalPlan& plan) {
    return render(plan);
}

} // namespace planner
