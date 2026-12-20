// src/planner/src/physical_planner.cpp
#include "planner/physical_planner.h"

#include "access_method/schema/schema.h"
#include "execution/expressions/arithmetic_expression.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/expressions/logic_expression.h"
#include "execution/plan_common.h"
#include "execution/plans/create_table_plan_node.h"
#include "execution/plans/delete_plan_node.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/group_by_plan_node.h"
#include "execution/plans/insert_plan_node.h"
#include "execution/plans/nested_loop_join_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "execution/plans/sort_plan_node.h"
#include "execution/plans/update_plan_node.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace planner {

namespace {

using access_method::Column;
using access_method::Schema;
using execution::AbstractExpression;
using execution::AbstractPlanNode;
using storage::Error;
using storage::Result;

using ExprResult = Result<AbstractExpression::Ref>;
using NodeResult = Result<AbstractPlanNode::Ref>;

// The columns an expression is resolved against: what the logical child outputs, and the
// physical schema that stands in the same positions.
struct Scope {
    const std::vector<LogicalColumn>& logical;
    const Schema&                     physical;
};

ExprResult exprError(const Error& error) { return ExprResult::err(error); }
NodeResult nodeError(const Error& error) { return NodeResult::err(error); }

ExprResult translate(const LogicalExpr& expr, const Scope& scope);

ExprResult translateColumn(const LogicalColumnRef& ref, const Scope& scope) {
    if (scope.logical.size() != scope.physical.columnCount()) {
        return exprError(Error::internal("Logical and physical outputs differ in width"));
    }
    for (std::size_t i = 0; i < scope.logical.size(); ++i) {
        const auto& source = scope.logical[i].source;
        if (source.has_value() && *source == ref.id) {
            return execution::ColumnValueExpression::create(scope.physical, i);
        }
    }
    return exprError(Error::internal("Column '" + ref.qualifier + "." + ref.name +
                                     "' is not produced by the node that reads it"));
}

ExprResult translateUnary(const LogicalUnary& unary, const Scope& scope) {
    auto operand = translate(*unary.operand, scope);
    if (operand.isErr()) {
        return operand;
    }
    if (unary.op == UnaryOp::Not) {
        return execution::LogicExpression::create(execution::LogicType::NOT, operand.take(),
                                                  nullptr);
    }
    return execution::ArithmeticExpression::create(
        execution::ArithmeticType::MUL, operand.take(),
        execution::ConstantExpression::create(access_method::Value{int32_t{-1}}));
}

ExprResult translateBinary(const LogicalBinary& binary, const Scope& scope) {
    auto left = translate(*binary.left, scope);
    if (left.isErr()) {
        return left;
    }
    auto right = translate(*binary.right, scope);
    if (right.isErr()) {
        return right;
    }

    using execution::ArithmeticType;
    using execution::ComparisonType;
    using execution::LogicType;

    switch (binary.op) {
        case BinaryOp::Add:
            return execution::ArithmeticExpression::create(ArithmeticType::ADD, left.take(), right.take());
        case BinaryOp::Sub:
            return execution::ArithmeticExpression::create(ArithmeticType::SUB, left.take(), right.take());
        case BinaryOp::Mul:
            return execution::ArithmeticExpression::create(ArithmeticType::MUL, left.take(), right.take());
        case BinaryOp::Div:
            return execution::ArithmeticExpression::create(ArithmeticType::DIV, left.take(), right.take());
        case BinaryOp::Eq:
            return execution::ComparisonExpression::create(ComparisonType::EQ, left.take(), right.take());
        case BinaryOp::Ne:
            return execution::ComparisonExpression::create(ComparisonType::NE, left.take(), right.take());
        case BinaryOp::Lt:
            return execution::ComparisonExpression::create(ComparisonType::LT, left.take(), right.take());
        case BinaryOp::Le:
            return execution::ComparisonExpression::create(ComparisonType::LE, left.take(), right.take());
        case BinaryOp::Gt:
            return execution::ComparisonExpression::create(ComparisonType::GT, left.take(), right.take());
        case BinaryOp::Ge:
            return execution::ComparisonExpression::create(ComparisonType::GE, left.take(), right.take());
        case BinaryOp::And:
            return execution::LogicExpression::create(LogicType::AND, left.take(), right.take());
        case BinaryOp::Or:
            return execution::LogicExpression::create(LogicType::OR, left.take(), right.take());
    }
    return exprError(Error::internal("Unknown binary operator"));
}

ExprResult translate(const LogicalExpr& expr, const Scope& scope) {
    switch (expr.kind) {
        case LogicalExprKind::Literal:
            return ExprResult::ok(execution::ConstantExpression::create(
                static_cast<const LogicalLiteral&>(expr).value));
        case LogicalExprKind::ColumnRef:
            return translateColumn(static_cast<const LogicalColumnRef&>(expr), scope);
        case LogicalExprKind::Unary:
            return translateUnary(static_cast<const LogicalUnary&>(expr), scope);
        case LogicalExprKind::Binary:
            return translateBinary(static_cast<const LogicalBinary&>(expr), scope);
    }
    return exprError(Error::internal("Unknown expression kind"));
}

Result<execution::TableRef> makeTableRef(const catalog::TableInfo& info) {
    std::vector<Column> columns;
    columns.reserve(info.columns.size());
    for (const catalog::ColumnInfo& column : info.columns) {
        columns.push_back(Column{column.name, column.type, column.length});
    }
    auto schema = Schema::create(std::move(columns));
    if (schema.isErr()) {
        return Result<execution::TableRef>::err(schema.error());
    }
    execution::TableRef table;
    table.table_id   = info.table_id;
    table.table_name = info.table_name;
    table.file_name  = info.file_name;
    table.schema     = schema.take();
    return Result<execution::TableRef>::ok(std::move(table));
}

// `base`, or if that is taken or longer than a column name may be, the first numbered
// variant that is free.
std::string uniqueName(const std::string& base, const std::set<std::string>& taken) {
    if (base.size() <= access_method::MAX_COLUMN_NAME_LENGTH && taken.count(base) == 0) {
        return base;
    }
    for (std::size_t k = 1;; ++k) {
        const std::string suffix = "_" + std::to_string(k);
        const std::size_t stem   = std::min(base.size(), access_method::MAX_COLUMN_NAME_LENGTH - suffix.size());
        std::string       candidate = base.substr(0, stem) + suffix;
        if (taken.count(candidate) == 0) {
            return candidate;
        }
    }
}

// Renames the columns of `right` that share a name with a column of `left`, so the join's
// combined schema is valid. Returns `right` itself if nothing clashes.
NodeResult disambiguate(AbstractPlanNode::Ref right, const std::vector<LogicalColumn>& logical,
                        const Schema& left_schema) {
    const std::vector<Column>& columns = right->outputSchema().columns();

    std::set<std::string> taken;
    for (const Column& column : left_schema.columns()) {
        taken.insert(column.name);
    }
    std::vector<bool> clashing(columns.size(), false);
    bool              any = false;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        clashing[i] = taken.count(columns[i].name) != 0;
        any         = any || clashing[i];
    }
    if (!any) {
        return NodeResult::ok(std::move(right));
    }
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (!clashing[i]) {
            taken.insert(columns[i].name);
        }
    }

    std::vector<AbstractExpression::Ref> exprs;
    std::vector<std::string>             aliases;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        auto expr = execution::ColumnValueExpression::create(right->outputSchema(), i);
        if (expr.isErr()) {
            return nodeError(expr.error());
        }
        exprs.push_back(expr.take());

        if (!clashing[i]) {
            aliases.push_back(columns[i].name);
            continue;
        }
        const std::string qualifier = i < logical.size() ? logical[i].qualifier : "";
        const std::string base      = qualifier.empty() ? columns[i].name
                                                        : qualifier + "." + columns[i].name;
        aliases.push_back(uniqueName(base, taken));
        taken.insert(aliases.back());
    }
    return execution::ProjectPlanNode::create(std::move(right), std::move(exprs),
                                              std::move(aliases));
}

// `scan_lock_mode` is the row lock a SeqScan reached through Filter/Scan takes on the rows it
// returns: S for a read, X when an UPDATE or DELETE sits on top and will write them.
NodeResult translateNode(const LogicalPlan& plan,
                         transaction::LockMode scan_lock_mode = transaction::LockMode::S);

// A filter directly over a table scan is pushed into the scan, which then evaluates it under
// the page latch and locks only the rows that match (a predicate that is not cheap enough to
// run under the latch is still pushed; the scan evaluates it off-latch, see
// AbstractExpression::isTrivial). A filter over anything else (a join, a sort, a stacked
// filter) stays a FilterPlanNode.
NodeResult translateFilter(const LogicalPlan& plan, transaction::LockMode scan_lock_mode) {
    const auto& filter = static_cast<const LogicalFilter&>(plan);
    if (plan.childAt(0)->kind == LogicalPlanKind::Scan) {
        auto table = makeTableRef(static_cast<const LogicalScan&>(*plan.childAt(0)).table);
        if (table.isErr()) {
            return nodeError(table.error());
        }
        auto predicate = translate(*filter.predicate,
                                   Scope{plan.childAt(0)->output(), table.value().schema});
        if (predicate.isErr()) {
            return nodeError(predicate.error());
        }
        return execution::SeqScanPlanNode::create(table.take(), predicate.take(), scan_lock_mode);
    }
    auto        child  = translateNode(*plan.childAt(0), scan_lock_mode);
    if (child.isErr()) {
        return child;
    }
    AbstractPlanNode::Ref node = child.take();

    auto predicate = translate(*filter.predicate,
                               Scope{plan.childAt(0)->output(), node->outputSchema()});
    if (predicate.isErr()) {
        return nodeError(predicate.error());
    }
    return execution::FilterPlanNode::create(std::move(node), predicate.take());
}

NodeResult translateProject(const LogicalPlan& plan) {
    const auto& project = static_cast<const LogicalProject&>(plan);
    auto        child   = translateNode(*plan.childAt(0));
    if (child.isErr()) {
        return child;
    }
    AbstractPlanNode::Ref node = child.take();

    const Scope                          scope{plan.childAt(0)->output(), node->outputSchema()};
    std::vector<AbstractExpression::Ref> exprs;
    std::vector<std::string>             names;
    for (std::size_t i = 0; i < project.expressions.size(); ++i) {
        auto expr = translate(*project.expressions[i], scope);
        if (expr.isErr()) {
            return nodeError(expr.error());
        }
        exprs.push_back(expr.take());
        names.push_back(plan.output()[i].name);
    }
    return execution::ProjectPlanNode::create(std::move(node), std::move(exprs),
                                              std::move(names));
}

NodeResult translateSort(const LogicalPlan& plan) {
    const auto& sort  = static_cast<const LogicalSort&>(plan);
    auto        child = translateNode(*plan.childAt(0));
    if (child.isErr()) {
        return child;
    }
    AbstractPlanNode::Ref node = child.take();

    const Scope                    scope{plan.childAt(0)->output(), node->outputSchema()};
    std::vector<execution::SortKey> keys;
    for (const LogicalSortKey& key : sort.keys) {
        auto expr = translate(*key.expression, scope);
        if (expr.isErr()) {
            return nodeError(expr.error());
        }
        keys.push_back(execution::SortKey{expr.take(), key.ascending});
    }
    return execution::SortPlanNode::create(std::move(node), std::move(keys));
}

execution::AggregateKind toExecutionKind(AggregateFunc func) {
    switch (func) {
        case AggregateFunc::CountStar: return execution::AggregateKind::CountStar;
        case AggregateFunc::Count:     return execution::AggregateKind::Count;
        case AggregateFunc::Sum:       return execution::AggregateKind::Sum;
        case AggregateFunc::Min:       return execution::AggregateKind::Min;
        case AggregateFunc::Max:       return execution::AggregateKind::Max;
        case AggregateFunc::Avg:       return execution::AggregateKind::Avg;
    }
    return execution::AggregateKind::CountStar;
}

// The group-by sorts its input on the keys itself (GroupByPlanNode wraps its child in a
// SortPlanNode), so this is a one-to-one translation. Its output columns are named after
// the logical ones, made unique: two keys can share a name (`a.id`, `b.id`).
NodeResult translateAggregate(const LogicalPlan& plan) {
    const auto& aggregate = static_cast<const LogicalAggregate&>(plan);
    auto        child     = translateNode(*plan.childAt(0));
    if (child.isErr()) {
        return child;
    }
    AbstractPlanNode::Ref node = child.take();

    const Scope        scope{plan.childAt(0)->output(), node->outputSchema()};
    std::set<std::string> taken;
    auto               nameOf = [&](std::size_t column) {
        std::string name = uniqueName(plan.output()[column].name, taken);
        taken.insert(name);
        return name;
    };

    std::vector<execution::GroupKey> keys;
    for (std::size_t i = 0; i < aggregate.keys.size(); ++i) {
        auto expr = translate(*aggregate.keys[i], scope);
        if (expr.isErr()) {
            return nodeError(expr.error());
        }
        keys.push_back(execution::GroupKey{expr.take(), nameOf(i)});
    }

    std::vector<execution::AggregateSpec> specs;
    for (std::size_t j = 0; j < aggregate.aggregates.size(); ++j) {
        const LogicalAggregateCall& call = aggregate.aggregates[j];
        execution::AggregateSpec spec;
        spec.kind = toExecutionKind(call.func);
        if (call.arg != nullptr) {
            auto expr = translate(*call.arg, scope);
            if (expr.isErr()) {
                return nodeError(expr.error());
            }
            spec.argument = expr.take();
        }
        spec.name = nameOf(keys.size() + j);
        specs.push_back(std::move(spec));
    }
    return execution::GroupByPlanNode::create(std::move(node), std::move(keys),
                                              std::move(specs));
}

NodeResult translateJoin(const LogicalPlan& plan) {
    const auto& join = static_cast<const LogicalJoin&>(plan);

    auto left = translateNode(*plan.childAt(0));
    if (left.isErr()) {
        return left;
    }
    auto right = translateNode(*plan.childAt(1));
    if (right.isErr()) {
        return right;
    }
    AbstractPlanNode::Ref left_node = left.take();

    auto fixed = disambiguate(right.take(), plan.childAt(1)->output(), left_node->outputSchema());
    if (fixed.isErr()) {
        return fixed;
    }
    AbstractPlanNode::Ref right_node = fixed.take();

    AbstractExpression::Ref predicate;
    if (join.condition != nullptr) {
        auto combined = execution::NestedLoopJoinPlanNode::joinSchema(left_node->outputSchema(),
                                                                      right_node->outputSchema());
        if (combined.isErr()) {
            return nodeError(combined.error());
        }
        auto translated = translate(*join.condition, Scope{plan.output(), combined.value()});
        if (translated.isErr()) {
            return nodeError(translated.error());
        }
        predicate = translated.take();
    }
    return execution::NestedLoopJoinPlanNode::create(std::move(left_node), std::move(right_node),
                                                     std::move(predicate));
}

NodeResult translateUpdate(const LogicalPlan& plan) {
    const auto& update = static_cast<const LogicalUpdate&>(plan);

    auto table = makeTableRef(update.table);
    if (table.isErr()) {
        return nodeError(table.error());
    }
    auto child = translateNode(*plan.childAt(0), transaction::LockMode::X);
    if (child.isErr()) {
        return child;
    }
    AbstractPlanNode::Ref node = child.take();

    const Scope                     scope{plan.childAt(0)->output(), node->outputSchema()};
    std::vector<execution::SetClause> clauses;
    for (const LogicalAssignment& assignment : update.assignments) {
        auto expr = translate(*assignment.expression, scope);
        if (expr.isErr()) {
            return nodeError(expr.error());
        }
        clauses.push_back(execution::SetClause{assignment.column_index, expr.take()});
    }
    return execution::UpdatePlanNode::create(table.take(), std::move(node), std::move(clauses));
}

NodeResult translateDelete(const LogicalPlan& plan) {
    const auto& del = static_cast<const LogicalDelete&>(plan);

    auto table = makeTableRef(del.table);
    if (table.isErr()) {
        return nodeError(table.error());
    }
    auto child = translateNode(*plan.childAt(0), transaction::LockMode::X);
    if (child.isErr()) {
        return child;
    }
    return execution::DeletePlanNode::create(table.take(), child.take());
}

NodeResult translateNode(const LogicalPlan& plan, transaction::LockMode scan_lock_mode) {
    switch (plan.kind) {
        case LogicalPlanKind::Scan: {
            auto table = makeTableRef(static_cast<const LogicalScan&>(plan).table);
            if (table.isErr()) {
                return nodeError(table.error());
            }
            return execution::SeqScanPlanNode::create(table.take(), nullptr, scan_lock_mode);
        }
        case LogicalPlanKind::Filter:  return translateFilter(plan, scan_lock_mode);
        case LogicalPlanKind::Project: return translateProject(plan);
        case LogicalPlanKind::Join:    return translateJoin(plan);
        case LogicalPlanKind::Sort:    return translateSort(plan);
        case LogicalPlanKind::Aggregate: return translateAggregate(plan);
        case LogicalPlanKind::Distinct:
            return nodeError(Error::planInvalid("SELECT DISTINCT is not supported yet: "
                                                "the execution engine has no distinct operator"));
        case LogicalPlanKind::Insert: {
            const auto& insert = static_cast<const LogicalInsert&>(plan);
            auto        table  = makeTableRef(insert.table);
            if (table.isErr()) {
                return nodeError(table.error());
            }
            return execution::InsertPlanNode::create(table.take(), insert.rows);
        }
        case LogicalPlanKind::Update: return translateUpdate(plan);
        case LogicalPlanKind::Delete: return translateDelete(plan);
        case LogicalPlanKind::CreateTable: {
            const auto& create = static_cast<const LogicalCreateTable&>(plan);
            if (create.no_op) {
                return NodeResult::ok(nullptr);
            }
            return execution::CreateTablePlanNode::create(create.table_name, create.columns);
        }
        case LogicalPlanKind::DropTable: {
            const auto& drop = static_cast<const LogicalDropTable&>(plan);
            if (drop.no_op) {
                return NodeResult::ok(nullptr);
            }
            return nodeError(Error::planInvalid("DROP TABLE is not supported yet: "
                                                "the catalog cannot remove a table"));
        }
    }
    return nodeError(Error::internal("Unknown logical plan node"));
}

} // namespace

storage::Result<AbstractPlanNode::Ref> planPhysical(const LogicalPlan& plan) {
    return translateNode(plan);
}

} // namespace planner
