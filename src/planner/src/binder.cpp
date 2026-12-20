// src/planner/src/binder.cpp
#include "planner/binder.h"

#include "access_method/schema/schema.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>

namespace planner {

namespace {

using access_method::Column;
using access_method::ColumnType;
using access_method::Row;
using access_method::Value;
using catalog::ColumnInfo;
using catalog::TableInfo;
using parser::SourcePos;
using storage::Error;

PlanError makeError(PlanErrorKind kind, std::string message, SourcePos pos) {
    return PlanError{kind, std::move(message), pos};
}

std::string typeName(ColumnType type) {
    return parser::columnTypeName(type);
}

// ---------------------------------------------------------------------------
// Scope
// ---------------------------------------------------------------------------

// One table visible to an expression. `info` points into the BindSession's cache.
struct ScopeEntry {
    std::string      qualifier;
    std::size_t      relation = 0;
    const TableInfo* info     = nullptr;
};

using Scope = std::vector<ScopeEntry>;

// ---------------------------------------------------------------------------
// Constant evaluation
// ---------------------------------------------------------------------------
//
// Evaluates an expression containing no column references. It mirrors the executor's
// arithmetic and comparison rules, with two differences that only make sense at plan
// time, where there is no row to blame: integer overflow and division by zero (integer OR
// floating) are errors rather than a wrap or an IEEE infinity.

bool isIntegral(const Value& v) {
    return std::holds_alternative<int32_t>(v) || std::holds_alternative<int64_t>(v);
}

int64_t asInt64(const Value& v) {
    return std::holds_alternative<int32_t>(v) ? std::get<int32_t>(v) : std::get<int64_t>(v);
}

double asDouble(const Value& v) {
    return std::holds_alternative<double>(v) ? std::get<double>(v)
                                             : static_cast<double>(asInt64(v));
}

PlanResult<Value> overflow(SourcePos pos) {
    return makeError(PlanErrorKind::InvalidValue, "numeric overflow in constant expression", pos);
}

PlanResult<Value> evalConstant(const LogicalExpr& expr, SourcePos pos);

// Builds the result of an integer operation, narrowing to INT32 where the static type is.
PlanResult<Value> integerResult(ColumnType type, int64_t value, SourcePos pos) {
    if (type == ColumnType::INT32) {
        if (value < std::numeric_limits<int32_t>::min() ||
            value > std::numeric_limits<int32_t>::max()) {
            return overflow(pos);
        }
        return Value{static_cast<int32_t>(value)};
    }
    return Value{value};
}

PlanResult<Value> evalArithmetic(const LogicalBinary& binary, const Value& l, const Value& r,
                                 SourcePos pos) {
    if (binary.type == ColumnType::DOUBLE) {
        const double lhs = asDouble(l);
        const double rhs = asDouble(r);
        double       out = 0;
        switch (binary.op) {
            case BinaryOp::Add: out = lhs + rhs; break;
            case BinaryOp::Sub: out = lhs - rhs; break;
            case BinaryOp::Mul: out = lhs * rhs; break;
            default:
                if (rhs == 0.0) {
                    return makeError(PlanErrorKind::InvalidValue,
                                     "division by zero in constant expression", pos);
                }
                out = lhs / rhs;
                break;
        }
        if (!std::isfinite(out)) {
            return overflow(pos);
        }
        return Value{out};
    }

    const int64_t lhs = asInt64(l);
    const int64_t rhs = asInt64(r);
    int64_t       out = 0;
    bool          overflowed = false;
    switch (binary.op) {
        case BinaryOp::Add: overflowed = __builtin_add_overflow(lhs, rhs, &out); break;
        case BinaryOp::Sub: overflowed = __builtin_sub_overflow(lhs, rhs, &out); break;
        case BinaryOp::Mul: overflowed = __builtin_mul_overflow(lhs, rhs, &out); break;
        default:
            if (rhs == 0) {
                return makeError(PlanErrorKind::InvalidValue,
                                 "division by zero in constant expression", pos);
            }
            if (lhs == std::numeric_limits<int64_t>::min() && rhs == -1) {
                overflowed = true;
            } else {
                out = lhs / rhs;
            }
            break;
    }
    if (overflowed) {
        return overflow(pos);
    }
    return integerResult(binary.type, out, pos);
}

bool applyComparison(BinaryOp op, int order) {
    switch (op) {
        case BinaryOp::Eq: return order == 0;
        case BinaryOp::Ne: return order != 0;
        case BinaryOp::Lt: return order < 0;
        case BinaryOp::Le: return order <= 0;
        case BinaryOp::Gt: return order > 0;
        default:           return order >= 0;
    }
}

template <typename T>
int threeWay(const T& a, const T& b) {
    return a < b ? -1 : (b < a ? 1 : 0);
}

PlanResult<Value> evalComparison(BinaryOp op, const Value& l, const Value& r) {
    int order = 0;
    if (const auto* ls = std::get_if<std::string>(&l)) {
        order = threeWay(*ls, std::get<std::string>(r));
    } else if (const auto* lb = std::get_if<bool>(&l)) {
        order = threeWay(*lb, std::get<bool>(r));
    } else if (isIntegral(l) && isIntegral(r)) {
        order = threeWay(asInt64(l), asInt64(r));
    } else {
        order = threeWay(asDouble(l), asDouble(r));
    }
    return Value{applyComparison(op, order)};
}

PlanResult<Value> evalConstant(const LogicalExpr& expr, SourcePos pos) {
    switch (expr.kind) {
        case LogicalExprKind::Literal:
            return static_cast<const LogicalLiteral&>(expr).value;
        case LogicalExprKind::ColumnRef:
            return makeError(PlanErrorKind::InvalidValue,
                             "a column reference is not a constant", pos);
        case LogicalExprKind::Unary: {
            const auto& unary   = static_cast<const LogicalUnary&>(expr);
            auto        operand = evalConstant(*unary.operand, pos);
            if (operand.isErr()) {
                return operand;
            }
            const Value& v = operand.value();
            if (unary.op == UnaryOp::Not) {
                return Value{!std::get<bool>(v)};
            }
            if (const auto* d = std::get_if<double>(&v)) {
                return Value{-*d};
            }
            const int64_t n = asInt64(v);
            if (n == std::numeric_limits<int64_t>::min()) {
                return overflow(pos);
            }
            return integerResult(expr.type, -n, pos);
        }
        case LogicalExprKind::Binary: {
            const auto& binary = static_cast<const LogicalBinary&>(expr);
            auto        left   = evalConstant(*binary.left, pos);
            if (left.isErr()) {
                return left;
            }
            // Short-circuit exactly as the executor's LogicExpression does, so that
            // `false AND (1/0 = 1)` is not an error at plan time and a success at run time.
            if (binary.op == BinaryOp::And && !std::get<bool>(left.value())) {
                return Value{false};
            }
            if (binary.op == BinaryOp::Or && std::get<bool>(left.value())) {
                return Value{true};
            }
            auto right = evalConstant(*binary.right, pos);
            if (right.isErr()) {
                return right;
            }
            if (binary.op == BinaryOp::And || binary.op == BinaryOp::Or) {
                return right;
            }
            if (isArithmetic(binary.op)) {
                return evalArithmetic(binary, left.value(), right.value(), pos);
            }
            return evalComparison(binary.op, left.value(), right.value());
        }
    }
    return makeError(PlanErrorKind::Unsupported, "unhandled expression", pos);
}

// ---------------------------------------------------------------------------
// Storing a value in a column
// ---------------------------------------------------------------------------

// The type-level rules for putting a value of static type `from` into `column`. `constant`
// relaxes INT64 -> INT32, because a constant's actual value can be range-checked.
PlanResult<void> checkStorable(ColumnType from, const ColumnInfo& column, bool constant,
                               SourcePos pos) {
    if (categoryOf(from) != categoryOf(column.type)) {
        return makeError(PlanErrorKind::TypeMismatch,
                         "cannot store a " + typeName(from) + " value in " +
                             typeName(column.type) + " column '" + column.name + "'",
                         pos);
    }
    if (categoryOf(from) != TypeCategory::Numeric) {
        return PlanResult<void>::ok();
    }
    const bool allowed = column.type == ColumnType::DOUBLE ||
                         (isInteger(from) && column.type == ColumnType::INT64) ||
                         (from == ColumnType::INT32 && column.type == ColumnType::INT32) ||
                         (constant && isInteger(from) && column.type == ColumnType::INT32);
    if (!allowed) {
        return makeError(PlanErrorKind::TypeMismatch,
                         "cannot store a " + typeName(from) + " value in " +
                             typeName(column.type) + " column '" + column.name +
                             "' without losing information",
                         pos);
    }
    return PlanResult<void>::ok();
}

// Converts a constant that passed checkStorable() to the exact Value alternative that
// `column` stores, checking the value itself (integer range, string length).
PlanResult<Value> coerceConstant(const Value& value, const ColumnInfo& column, SourcePos pos) {
    switch (column.type) {
        case ColumnType::INT32: {
            const int64_t n = asInt64(value);
            if (n < std::numeric_limits<int32_t>::min() ||
                n > std::numeric_limits<int32_t>::max()) {
                return makeError(PlanErrorKind::InvalidValue,
                                 "value " + std::to_string(n) + " is out of range for INT32 column '" +
                                     column.name + "'",
                                 pos);
            }
            return Value{static_cast<int32_t>(n)};
        }
        case ColumnType::INT64:
            return Value{asInt64(value)};
        case ColumnType::DOUBLE:
            return Value{asDouble(value)};
        case ColumnType::BOOLEAN:
            return value;
        case ColumnType::CHAR:
        case ColumnType::VARCHAR: {
            const std::string& text = std::get<std::string>(value);
            if (text.size() > column.length) {
                return makeError(PlanErrorKind::InvalidValue,
                                 "string of " + std::to_string(text.size()) + " bytes is longer than " +
                                     typeName(column.type) + "(" + std::to_string(column.length) +
                                     ") column '" + column.name + "'",
                                 pos);
            }
            return value;
        }
    }
    return makeError(PlanErrorKind::Unsupported, "unhandled column type", pos);
}

// ---------------------------------------------------------------------------
// Expression binding
// ---------------------------------------------------------------------------

LogicalExprRef literalOf(const parser::LiteralExpr::Value& value) {
    struct Visitor {
        Value operator()(int64_t i) const {
            if (i >= std::numeric_limits<int32_t>::min() && i <= std::numeric_limits<int32_t>::max()) {
                return Value{static_cast<int32_t>(i)};
            }
            return Value{i};
        }
        Value operator()(double d) const { return Value{d}; }
        Value operator()(bool b) const { return Value{b}; }
        Value operator()(const std::string& s) const { return Value{s}; }
    };
    return std::make_unique<LogicalLiteral>(std::visit(Visitor{}, value));
}

BinaryOp convert(parser::BinaryOp op) {
    switch (op) {
        case parser::BinaryOp::Add: return BinaryOp::Add;
        case parser::BinaryOp::Sub: return BinaryOp::Sub;
        case parser::BinaryOp::Mul: return BinaryOp::Mul;
        case parser::BinaryOp::Div: return BinaryOp::Div;
        case parser::BinaryOp::Eq:  return BinaryOp::Eq;
        case parser::BinaryOp::Ne:  return BinaryOp::Ne;
        case parser::BinaryOp::Lt:  return BinaryOp::Lt;
        case parser::BinaryOp::Le:  return BinaryOp::Le;
        case parser::BinaryOp::Gt:  return BinaryOp::Gt;
        case parser::BinaryOp::Ge:  return BinaryOp::Ge;
        case parser::BinaryOp::And: return BinaryOp::And;
        case parser::BinaryOp::Or:  return BinaryOp::Or;
    }
    return BinaryOp::Eq;
}

const char* opText(parser::BinaryOp op) {
    switch (op) {
        case parser::BinaryOp::Add: return "+";
        case parser::BinaryOp::Sub: return "-";
        case parser::BinaryOp::Mul: return "*";
        case parser::BinaryOp::Div: return "/";
        case parser::BinaryOp::Eq:  return "=";
        case parser::BinaryOp::Ne:  return "<>";
        case parser::BinaryOp::Lt:  return "<";
        case parser::BinaryOp::Le:  return "<=";
        case parser::BinaryOp::Gt:  return ">";
        case parser::BinaryOp::Ge:  return ">=";
        case parser::BinaryOp::And: return "AND";
        case parser::BinaryOp::Or:  return "OR";
    }
    return "?";
}

bool containsCall(const parser::Expr& expr) {
    switch (expr.kind) {
        case parser::ExprKind::Call:  return true;
        case parser::ExprKind::Unary:
            return containsCall(*static_cast<const parser::UnaryExpr&>(expr).operand);
        case parser::ExprKind::Binary: {
            const auto& binary = static_cast<const parser::BinaryExpr&>(expr);
            return containsCall(*binary.left) || containsCall(*binary.right);
        }
        default: return false;
    }
}

std::string toUpper(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return text;
}

std::string toLower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

// What a grouped query's select items and HAVING are bound against: the GROUP BY keys
// (already bound over the FROM scope) and the aggregate calls found so far. Binding an
// expression in this mode does not produce a tree over base-table columns but one over
// the Aggregate node's OUTPUT: a subexpression that equals a key becomes a reference to
// that key's output column, and an aggregate call becomes a reference to its column.
struct GroupContext {
    std::vector<LogicalExprRef>       keys;
    std::vector<std::string>          key_text; // toString() of each key, to compare by
    std::vector<LogicalAggregateCall> aggregates;
    std::vector<std::string>          aggregate_text;
};

class ExprBinder {
public:
    // `scope == nullptr` means no columns may be referenced (INSERT ... VALUES). A
    // `group` switches to binding over a grouped query's output (see GroupContext);
    // without one, an aggregate call is an error.
    explicit ExprBinder(const Scope* scope, GroupContext* group = nullptr)
        : scope_(scope), group_(group) {}

    PlanResult<LogicalExprRef> bind(const parser::Expr& expr) const {
        return group_ != nullptr ? bindGrouped(expr) : bindPlain(expr);
    }

private:
    PlanResult<LogicalExprRef> bindGrouped(const parser::Expr& expr) const {
        if (expr.kind == parser::ExprKind::Call) {
            return bindAggregate(static_cast<const parser::CallExpr&>(expr));
        }
        if (expr.kind != parser::ExprKind::Star && !containsCall(expr)) {
            // Is the whole subexpression one of the GROUP BY keys?
            auto plain = ExprBinder(scope_).bind(expr);
            if (plain.isErr()) {
                return plain;
            }
            const std::string text = toString(*plain.value());
            for (std::size_t i = 0; i < group_->keys.size(); ++i) {
                if (group_->key_text[i] == text) {
                    return groupKeyRef(*group_->keys[i], i);
                }
            }
        }
        if (expr.kind == parser::ExprKind::ColumnRef) {
            const auto& ref = static_cast<const parser::ColumnRefExpr&>(expr);
            return makeError(PlanErrorKind::TypeMismatch,
                             "column '" + (ref.table ? *ref.table + "." : std::string()) + ref.column +
                                 "' must appear in the GROUP BY clause or be used in an "
                                 "aggregate function",
                             ref.pos);
        }
        return bindPlain(expr);
    }

    PlanResult<LogicalExprRef> bindAggregate(const parser::CallExpr& call) const {
        const std::string upper = toUpper(call.name);
        AggregateFunc             func  = AggregateFunc::Count;
        if (upper == "COUNT") {
            func = call.star ? AggregateFunc::CountStar : AggregateFunc::Count;
        } else if (upper == "SUM") {
            func = AggregateFunc::Sum;
        } else if (upper == "MIN") {
            func = AggregateFunc::Min;
        } else if (upper == "MAX") {
            func = AggregateFunc::Max;
        } else if (upper == "AVG") {
            func = AggregateFunc::Avg;
        } else {
            return makeError(PlanErrorKind::Unsupported,
                             "unknown function '" + call.name +
                                 "' (the aggregates are COUNT, SUM, MIN, MAX and AVG)",
                             call.pos);
        }
        if (call.star && upper != "COUNT") {
            return makeError(PlanErrorKind::Unsupported,
                             "'*' is only allowed as the argument of COUNT, not " + upper, call.pos);
        }

        LogicalAggregateCall aggregate;
        aggregate.func = func;
        std::string text = toLower(call.name) + "(*)";
        if (!call.star) {
            auto arg = ExprBinder(scope_).bind(*call.arg);
            if (arg.isErr()) {
                return arg;
            }
            if ((func == AggregateFunc::Sum || func == AggregateFunc::Avg) &&
                categoryOf(arg.value()->type) != TypeCategory::Numeric) {
                return makeError(PlanErrorKind::TypeMismatch,
                                 upper + " needs a numeric argument, got " + typeName(arg.value()->type),
                                 call.pos);
            }
            aggregate.arg = arg.take();
            text          = toLower(call.name) + "(" + toString(*aggregate.arg) + ")";
        }

        std::size_t index = group_->aggregates.size();
        for (std::size_t i = 0; i < group_->aggregate_text.size(); ++i) {
            if (group_->aggregate_text[i] == text) {
                index = i;
                break;
            }
        }
        if (index == group_->aggregates.size()) {
            group_->aggregates.push_back(std::move(aggregate));
            group_->aggregate_text.push_back(std::move(text));
        }
        return aggregateRef(group_->aggregates[index], group_->keys.size(), index);
    }

    PlanResult<LogicalExprRef> bindPlain(const parser::Expr& expr) const {
        switch (expr.kind) {
            case parser::ExprKind::Call:
                return makeError(PlanErrorKind::Unsupported,
                                 "aggregate function " + toUpper(static_cast<const parser::CallExpr&>(expr).name) +
                                     " is not allowed here (not in WHERE, ON, GROUP BY, "
                                     "UPDATE, or inside another aggregate)",
                                 expr.pos);
            case parser::ExprKind::Literal:
                return literalOf(static_cast<const parser::LiteralExpr&>(expr).value);
            case parser::ExprKind::ColumnRef:
                return bindColumn(static_cast<const parser::ColumnRefExpr&>(expr));
            case parser::ExprKind::Star:
                return makeError(PlanErrorKind::Unsupported,
                                 "'*' is only allowed as a whole select item", expr.pos);
            case parser::ExprKind::Unary:
                return bindUnary(static_cast<const parser::UnaryExpr&>(expr));
            case parser::ExprKind::Binary:
                return bindBinary(static_cast<const parser::BinaryExpr&>(expr));
        }
        return makeError(PlanErrorKind::Unsupported, "unhandled expression", expr.pos);
    }

    PlanResult<LogicalExprRef> bindColumn(const parser::ColumnRefExpr& ref) const {
        if (scope_ == nullptr) {
            return makeError(PlanErrorKind::InvalidValue,
                             "column '" + ref.column + "' cannot be used here; only constants "
                             "are allowed in VALUES",
                             ref.pos);
        }

        const ScopeEntry* match = nullptr;
        std::size_t       ordinal = 0;

        if (ref.table) {
            for (const ScopeEntry& entry : *scope_) {
                if (entry.qualifier == *ref.table) {
                    match = &entry;
                    break;
                }
            }
            if (match == nullptr) {
                return makeError(PlanErrorKind::TableNotFound,
                                 "no table or alias named '" + *ref.table + "' in this query",
                                 ref.pos);
            }
            auto found = findColumn(*match->info, ref.column);
            if (!found) {
                return makeError(PlanErrorKind::ColumnNotFound,
                                 "no column '" + ref.column + "' in '" + match->qualifier + "'",
                                 ref.pos);
            }
            ordinal = *found;
        } else {
            for (const ScopeEntry& entry : *scope_) {
                auto found = findColumn(*entry.info, ref.column);
                if (!found) {
                    continue;
                }
                if (match != nullptr) {
                    return makeError(PlanErrorKind::AmbiguousColumn,
                                     "column '" + ref.column + "' is ambiguous: it exists in both '" +
                                         match->qualifier + "' and '" + entry.qualifier + "'",
                                     ref.pos);
                }
                match   = &entry;
                ordinal = *found;
            }
            if (match == nullptr) {
                return makeError(PlanErrorKind::ColumnNotFound,
                                 "no column named '" + ref.column + "'", ref.pos);
            }
        }

        const ColumnInfo& column = match->info->columns[ordinal];
        return LogicalExprRef(std::make_unique<LogicalColumnRef>(
            ColumnId{match->relation, ordinal}, match->qualifier, column.name, column.type,
            column.length));
    }

    PlanResult<LogicalExprRef> bindUnary(const parser::UnaryExpr& unary) const {
        auto operand = bind(*unary.operand);
        if (operand.isErr()) {
            return operand;
        }
        LogicalExprRef child = operand.take();
        if (unary.op == parser::UnaryOp::Not) {
            if (child->type != ColumnType::BOOLEAN) {
                return makeError(PlanErrorKind::TypeMismatch,
                                 "NOT needs a BOOLEAN operand, got " + typeName(child->type),
                                 unary.pos);
            }
            return LogicalExprRef(std::make_unique<LogicalUnary>(UnaryOp::Not, std::move(child)));
        }
        if (categoryOf(child->type) != TypeCategory::Numeric) {
            return makeError(PlanErrorKind::TypeMismatch,
                             "unary '-' needs a numeric operand, got " + typeName(child->type),
                             unary.pos);
        }
        return LogicalExprRef(std::make_unique<LogicalUnary>(UnaryOp::Negate, std::move(child)));
    }

    PlanResult<LogicalExprRef> bindBinary(const parser::BinaryExpr& binary) const {
        auto left = bind(*binary.left);
        if (left.isErr()) {
            return left;
        }
        auto right = bind(*binary.right);
        if (right.isErr()) {
            return right;
        }
        LogicalExprRef l = left.take();
        LogicalExprRef r = right.take();
        const BinaryOp op = convert(binary.op);

        const TypeCategory lc = categoryOf(l->type);
        const TypeCategory rc = categoryOf(r->type);
        const std::string  operands = typeName(l->type) + " and " + typeName(r->type);

        if (isArithmetic(op)) {
            if (lc != TypeCategory::Numeric || rc != TypeCategory::Numeric) {
                return makeError(PlanErrorKind::TypeMismatch,
                                 std::string("'") + opText(binary.op) +
                                     "' needs numeric operands, got " + operands,
                                 binary.pos);
            }
        } else if (isComparison(op)) {
            if (lc != rc) {
                return makeError(PlanErrorKind::TypeMismatch,
                                 "cannot compare " + operands + " with '" + opText(binary.op) + "'",
                                 binary.pos);
            }
        } else if (l->type != ColumnType::BOOLEAN || r->type != ColumnType::BOOLEAN) {
            return makeError(PlanErrorKind::TypeMismatch,
                             std::string(opText(binary.op)) + " needs BOOLEAN operands, got " + operands,
                             binary.pos);
        }
        return LogicalExprRef(std::make_unique<LogicalBinary>(op, std::move(l), std::move(r)));
    }

    static std::optional<std::size_t> findColumn(const TableInfo& table, const std::string& name) {
        for (std::size_t i = 0; i < table.columns.size(); ++i) {
            if (table.columns[i].name == name) {
                return i;
            }
        }
        return std::nullopt;
    }

    const Scope*  scope_;
    GroupContext* group_;
};

// ---------------------------------------------------------------------------
// One bind() call
// ---------------------------------------------------------------------------

class BindSession {
public:
    explicit BindSession(CatalogReader& catalog) : catalog_(&catalog) {}

    PlanResult<BoundStatement> bind(const parser::Statement& statement) {
        struct Visitor {
            BindSession& self;
            PlanResult<BoundStatement> operator()(const parser::SelectStatement& s) const {
                return BindSession::wrap(self.bindSelect(s));
            }
            PlanResult<BoundStatement> operator()(const parser::InsertStatement& s) const {
                return BindSession::wrap(self.bindInsert(s));
            }
            PlanResult<BoundStatement> operator()(const parser::UpdateStatement& s) const {
                return BindSession::wrap(self.bindUpdate(s));
            }
            PlanResult<BoundStatement> operator()(const parser::DeleteStatement& s) const {
                return BindSession::wrap(self.bindDelete(s));
            }
            PlanResult<BoundStatement> operator()(const parser::CreateTableStatement& s) const {
                return BindSession::wrap(self.bindCreate(s));
            }
            PlanResult<BoundStatement> operator()(const parser::DropTableStatement& s) const {
                return BindSession::wrap(self.bindDrop(s));
            }
            PlanResult<BoundStatement> operator()(const parser::TransactionStatement&) const {
                return makeError(PlanErrorKind::InvalidValue, "Transaction control is handled by Database", {});
            }
        };
        return std::visit(Visitor{*this}, statement);
    }

    template <typename T>
    static PlanResult<BoundStatement> wrap(PlanResult<T> result) {
        if (result.isErr()) {
            return result.error();
        }
        return BoundStatement(result.take());
    }

private:
    // --- catalog ----------------------------------------------------------

    // The table's catalog entry, or nullptr if there is no such table. A catalog failure
    // other than "not found" is an error.
    PlanResult<const TableInfo*> lookup(const std::string& name, SourcePos pos) {
        auto cached = cache_.find(name);
        if (cached != cache_.end()) {
            return &cached->second;
        }
        auto result = catalog_->getTableInfo(name);
        if (result.isErr()) {
            if (result.error().code == Error::Code::TableNotFound) {
                return static_cast<const TableInfo*>(nullptr);
            }
            return makeError(PlanErrorKind::Catalog, result.error().message, pos);
        }
        return &cache_.emplace(name, result.take()).first->second;
    }

    PlanResult<const TableInfo*> require(const std::string& name, SourcePos pos) {
        auto found = lookup(name, pos);
        if (found.isErr()) {
            return found;
        }
        if (found.value() == nullptr) {
            return makeError(PlanErrorKind::TableNotFound, "no table named '" + name + "'", pos);
        }
        return found;
    }

    PlanResult<BoundTable> bindTable(const parser::TableReference& ref, std::size_t relation,
                                     const Scope& visible) {
        auto info = require(ref.name, ref.pos);
        if (info.isErr()) {
            return info.error();
        }
        BoundTable table;
        table.info      = *info.value();
        table.qualifier = ref.alias ? *ref.alias : ref.name;
        table.relation  = relation;
        for (const ScopeEntry& entry : visible) {
            if (entry.qualifier == table.qualifier) {
                return makeError(PlanErrorKind::DuplicateAlias,
                                 "'" + table.qualifier + "' appears more than once in FROM; "
                                 "give one of them an alias",
                                 ref.pos);
            }
        }
        return table;
    }

    ScopeEntry entryOf(const BoundTable& table) {
        // `info` must outlive the BoundTable it is read from, so point at the cache.
        return ScopeEntry{table.qualifier, table.relation, &cache_.at(table.info.table_name)};
    }

    // --- expressions ------------------------------------------------------

    PlanResult<LogicalExprRef> bindBoolean(const parser::Expr& expr, const Scope& scope,
                                           const char* clause, GroupContext* group = nullptr) {
        auto bound = ExprBinder(&scope, group).bind(expr);
        if (bound.isErr()) {
            return bound;
        }
        if (bound.value()->type != ColumnType::BOOLEAN) {
            return makeError(PlanErrorKind::TypeMismatch,
                             std::string(clause) + " must be a BOOLEAN expression, got " +
                                 typeName(bound.value()->type),
                             expr.pos);
        }
        return bound.take();
    }

    // --- SELECT -----------------------------------------------------------

    PlanResult<BoundSelect> bindSelect(const parser::SelectStatement& stmt) {
        BoundSelect result;
        result.distinct = stmt.distinct;

        Scope scope;
        auto  from = bindTable(stmt.from, 0, scope);
        if (from.isErr()) {
            return from.error();
        }
        result.from = from.take();
        scope.push_back(entryOf(result.from));

        for (const parser::JoinClause& join : stmt.joins) {
            auto table = bindTable(join.table, scope.size(), scope);
            if (table.isErr()) {
                return table.error();
            }
            BoundJoin bound;
            bound.type  = join.type == parser::JoinType::Cross ? JoinType::Cross : JoinType::Inner;
            bound.table = table.take();
            scope.push_back(entryOf(bound.table));

            if (join.condition != nullptr) {
                // The ON clause sees the tables up to and including its own join.
                auto condition = bindBoolean(*join.condition, scope, "ON condition");
                if (condition.isErr()) {
                    return condition.error();
                }
                bound.condition = condition.take();
            }
            result.joins.push_back(std::move(bound));
        }

        if (stmt.where != nullptr) {
            auto where = bindBoolean(*stmt.where, scope, "WHERE");
            if (where.isErr()) {
                return where.error();
            }
            result.where = where.take();
        }

        bool grouped = !stmt.group_by.empty() || stmt.having != nullptr;
        for (const parser::SelectItem& item : stmt.items) {
            grouped = grouped || containsCall(*item.expr);
        }

        GroupContext group;
        if (grouped) {
            for (const auto& key : stmt.group_by) {
                auto bound = ExprBinder(&scope).bind(*key);
                if (bound.isErr()) {
                    return bound.error();
                }
                std::string text = toString(*bound.value());
                if (std::find(group.key_text.begin(), group.key_text.end(), text) !=
                    group.key_text.end()) {
                    continue; // GROUP BY a, a
                }
                group.keys.push_back(bound.take());
                group.key_text.push_back(std::move(text));
            }
        }

        for (const parser::SelectItem& item : stmt.items) {
            auto expanded = bindItem(item, scope, result.items.size() + 1, result.items,
                                     grouped ? &group : nullptr);
            if (expanded.isErr()) {
                return expanded.error();
            }
        }

        if (stmt.having != nullptr) {
            auto having = bindBoolean(*stmt.having, scope, "HAVING", &group);
            if (having.isErr()) {
                return having.error();
            }
            result.having = having.take();
        }

        if (grouped) {
            result.grouped    = true;
            result.group_keys = std::move(group.keys);
            result.aggregates = std::move(group.aggregates);
        }
        return result;
    }

    // Appends the output column(s) for one select item.
    PlanResult<void> bindItem(const parser::SelectItem& item, const Scope& scope,
                              std::size_t position, std::vector<BoundSelectItem>& out,
                              GroupContext* group) {
        if (const auto* star = parser::exprAs<parser::StarExpr>(*item.expr)) {
            bool any = false;
            for (const ScopeEntry& entry : scope) {
                if (star->table && entry.qualifier != *star->table) {
                    continue;
                }
                any = true;
                for (std::size_t i = 0; i < entry.info->columns.size(); ++i) {
                    const ColumnInfo& column = entry.info->columns[i];
                    LogicalExprRef    ref    = std::make_unique<LogicalColumnRef>(
                        ColumnId{entry.relation, i}, entry.qualifier, column.name, column.type,
                        column.length);
                    if (group != nullptr) {
                        // `*` over a grouped query: every column must itself be a key.
                        const std::string text = toString(*ref);
                        std::size_t       key  = group->keys.size();
                        for (std::size_t k = 0; k < group->keys.size(); ++k) {
                            if (group->key_text[k] == text) {
                                key = k;
                                break;
                            }
                        }
                        if (key == group->keys.size()) {
                            return makeError(PlanErrorKind::TypeMismatch,
                                             "column '" + text + "' must appear in the GROUP BY "
                                             "clause or be used in an aggregate function",
                                             star->pos);
                        }
                        ref = groupKeyRef(*group->keys[key], key);
                    }
                    out.push_back(BoundSelectItem{std::move(ref), column.name});
                }
            }
            if (!any) {
                return makeError(PlanErrorKind::TableNotFound,
                                 "no table or alias named '" + *star->table + "' in this query",
                                 star->pos);
            }
            return PlanResult<void>::ok();
        }

        auto bound = ExprBinder(&scope, group).bind(*item.expr);
        if (bound.isErr()) {
            return bound.error();
        }
        std::string name;
        if (item.alias) {
            name = *item.alias;
        } else if (const auto* ref = parser::exprAs<parser::ColumnRefExpr>(*item.expr)) {
            name = ref->column;
        } else {
            name = "expr" + std::to_string(position);
        }
        out.push_back(BoundSelectItem{bound.take(), std::move(name)});
        return PlanResult<void>::ok();
    }

    // --- INSERT -----------------------------------------------------------

    PlanResult<BoundInsert> bindInsert(const parser::InsertStatement& stmt) {
        auto info = require(stmt.table, stmt.table_pos);
        if (info.isErr()) {
            return info.error();
        }
        const TableInfo& table = *info.value();

        BoundInsert result;
        result.table = table;
        const ExprBinder binder(nullptr);

        for (const auto& row : stmt.rows) {
            if (row.size() != table.columns.size()) {
                return makeError(PlanErrorKind::InvalidValue,
                                 "table '" + table.table_name + "' has " +
                                     std::to_string(table.columns.size()) + " columns but " +
                                     std::to_string(row.size()) + " values were given",
                                 row.front()->pos);
            }
            std::vector<Value> values;
            values.reserve(row.size());
            for (std::size_t i = 0; i < row.size(); ++i) {
                auto value = bindStoredConstant(*row[i], table.columns[i], binder);
                if (value.isErr()) {
                    return value.error();
                }
                values.push_back(value.take());
            }
            result.rows.emplace_back(std::move(values));
        }
        return result;
    }

    // Binds `expr`, folds it to a constant and coerces it to what `column` stores.
    PlanResult<Value> bindStoredConstant(const parser::Expr& expr, const ColumnInfo& column,
                                         const ExprBinder& binder) {
        auto bound = binder.bind(expr);
        if (bound.isErr()) {
            return bound.error();
        }
        auto storable = checkStorable(bound.value()->type, column, true, expr.pos);
        if (storable.isErr()) {
            return storable.error();
        }
        auto folded = evalConstant(*bound.value(), expr.pos);
        if (folded.isErr()) {
            return folded;
        }
        return coerceConstant(folded.value(), column, expr.pos);
    }

    // --- UPDATE / DELETE --------------------------------------------------

    PlanResult<BoundTable> bindTarget(const std::string& name, SourcePos pos) {
        auto info = require(name, pos);
        if (info.isErr()) {
            return info.error();
        }
        BoundTable table;
        table.info      = *info.value();
        table.qualifier = name;
        table.relation  = 0;
        return table;
    }

    PlanResult<BoundUpdate> bindUpdate(const parser::UpdateStatement& stmt) {
        auto target = bindTarget(stmt.table, stmt.table_pos);
        if (target.isErr()) {
            return target.error();
        }
        BoundUpdate result;
        result.table = target.take();
        const Scope scope{entryOf(result.table)};
        const TableInfo& table = result.table.info;

        std::set<std::size_t> assigned;
        for (const parser::Assignment& a : stmt.assignments) {
            std::size_t ordinal = table.columns.size();
            for (std::size_t i = 0; i < table.columns.size(); ++i) {
                if (table.columns[i].name == a.column) {
                    ordinal = i;
                    break;
                }
            }
            if (ordinal == table.columns.size()) {
                return makeError(PlanErrorKind::ColumnNotFound,
                                 "no column '" + a.column + "' in '" + table.table_name + "'", a.pos);
            }
            if (!assigned.insert(ordinal).second) {
                return makeError(PlanErrorKind::DuplicateColumn,
                                 "column '" + a.column + "' is assigned more than once", a.pos);
            }
            const ColumnInfo& column = table.columns[ordinal];

            const ExprBinder binder(&scope);
            auto bound = binder.bind(*a.value);
            if (bound.isErr()) {
                return bound.error();
            }
            LogicalExprRef expression = bound.take();
            const bool     constant   = !referencesColumns(*expression);

            auto storable = checkStorable(expression->type, column, constant, a.value->pos);
            if (storable.isErr()) {
                return storable.error();
            }
            if (constant) {
                // Fold it, so the plan holds the value exactly as the column stores it.
                auto folded = evalConstant(*expression, a.value->pos);
                if (folded.isErr()) {
                    return folded.error();
                }
                auto coerced = coerceConstant(folded.value(), column, a.value->pos);
                if (coerced.isErr()) {
                    return coerced.error();
                }
                expression = std::make_unique<LogicalLiteral>(coerced.take());
            }
            result.assignments.push_back(LogicalAssignment{ordinal, std::move(expression)});
        }

        if (stmt.where != nullptr) {
            auto where = bindBoolean(*stmt.where, scope, "WHERE");
            if (where.isErr()) {
                return where.error();
            }
            result.where = where.take();
        }
        return result;
    }

    PlanResult<BoundDelete> bindDelete(const parser::DeleteStatement& stmt) {
        auto target = bindTarget(stmt.table, stmt.table_pos);
        if (target.isErr()) {
            return target.error();
        }
        BoundDelete result;
        result.table = target.take();
        if (stmt.where != nullptr) {
            const Scope scope{entryOf(result.table)};
            auto        where = bindBoolean(*stmt.where, scope, "WHERE");
            if (where.isErr()) {
                return where.error();
            }
            result.where = where.take();
        }
        return result;
    }

    // --- DDL --------------------------------------------------------------

    PlanResult<BoundCreateTable> bindCreate(const parser::CreateTableStatement& stmt) {
        auto schema = access_method::Schema::create(stmt.columns);
        if (schema.isErr()) {
            return makeError(PlanErrorKind::InvalidSchema, schema.error().message, stmt.table_pos);
        }
        auto existing = lookup(stmt.table, stmt.table_pos);
        if (existing.isErr()) {
            return existing.error();
        }
        BoundCreateTable result;
        result.table         = stmt.table;
        result.if_not_exists = stmt.if_not_exists;
        result.columns       = stmt.columns;
        if (existing.value() != nullptr) {
            if (!stmt.if_not_exists) {
                return makeError(PlanErrorKind::TableExists,
                                 "table '" + stmt.table + "' already exists", stmt.table_pos);
            }
            result.already_exists = true;
        }
        return result;
    }

    PlanResult<BoundDropTable> bindDrop(const parser::DropTableStatement& stmt) {
        auto existing = lookup(stmt.table, stmt.table_pos);
        if (existing.isErr()) {
            return existing.error();
        }
        BoundDropTable result;
        result.table     = stmt.table;
        result.if_exists = stmt.if_exists;
        if (existing.value() != nullptr) {
            result.info = *existing.value();
        } else if (!stmt.if_exists) {
            return makeError(PlanErrorKind::TableNotFound, "no table named '" + stmt.table + "'",
                             stmt.table_pos);
        }
        return result;
    }

    CatalogReader*                   catalog_;
    std::map<std::string, TableInfo> cache_; // node-based: pointers into it stay valid
};

} // namespace

PlanResult<BoundStatement> Binder::bind(const parser::Statement& statement) {
    BindSession session(*catalog_);
    return session.bind(statement);
}

} // namespace planner
