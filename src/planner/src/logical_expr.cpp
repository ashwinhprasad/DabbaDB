// src/planner/src/logical_expr.cpp
#include "planner/logical_expr.h"

#include <charconv>
#include <cmath>
#include <type_traits>
#include <variant>

namespace planner {

using access_method::ColumnType;
using access_method::Value;

TypeCategory categoryOf(ColumnType type) {
    switch (type) {
        case ColumnType::INT32:
        case ColumnType::INT64:
        case ColumnType::DOUBLE:  return TypeCategory::Numeric;
        case ColumnType::BOOLEAN: return TypeCategory::Boolean;
        case ColumnType::CHAR:
        case ColumnType::VARCHAR: return TypeCategory::String;
    }
    return TypeCategory::Numeric;
}

bool isInteger(ColumnType type) {
    return type == ColumnType::INT32 || type == ColumnType::INT64;
}

ColumnType typeOf(const Value& value) {
    struct Visitor {
        ColumnType operator()(int32_t) const { return ColumnType::INT32; }
        ColumnType operator()(int64_t) const { return ColumnType::INT64; }
        ColumnType operator()(double) const { return ColumnType::DOUBLE; }
        ColumnType operator()(bool) const { return ColumnType::BOOLEAN; }
        ColumnType operator()(const std::string&) const { return ColumnType::VARCHAR; }
    };
    return std::visit(Visitor{}, value);
}

namespace {

uint32_t lengthOf(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        return static_cast<uint32_t>(text->size());
    }
    return 0;
}

const char* binaryOpName(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add: return "+";
        case BinaryOp::Sub: return "-";
        case BinaryOp::Mul: return "*";
        case BinaryOp::Div: return "/";
        case BinaryOp::Eq:  return "=";
        case BinaryOp::Ne:  return "<>";
        case BinaryOp::Lt:  return "<";
        case BinaryOp::Le:  return "<=";
        case BinaryOp::Gt:  return ">";
        case BinaryOp::Ge:  return ">=";
        case BinaryOp::And: return "and";
        case BinaryOp::Or:  return "or";
    }
    return "?";
}

std::string quote(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        out.push_back(c);
        if (c == '\'') {
            out.push_back('\'');
        }
    }
    out.push_back('\'');
    return out;
}

std::string doubleToString(double d) {
    if (std::isnan(d)) return "nan";
    if (std::isinf(d)) return d < 0 ? "-inf" : "inf";
    char buffer[64];
    auto [end, ec] = std::to_chars(buffer, buffer + sizeof buffer, d);
    std::string out(buffer, end);
    if (out.find_first_of(".e") == std::string::npos) {
        out += ".0";
    }
    return out;
}

void render(const LogicalExpr& expr, std::string& out) {
    switch (expr.kind) {
        case LogicalExprKind::Literal:
            out += valueToString(static_cast<const LogicalLiteral&>(expr).value);
            return;
        case LogicalExprKind::ColumnRef: {
            const auto& ref = static_cast<const LogicalColumnRef&>(expr);
            out += ref.qualifier.empty() ? ref.name : ref.qualifier + "." + ref.name;
            return;
        }
        case LogicalExprKind::Unary: {
            const auto& unary = static_cast<const LogicalUnary&>(expr);
            out += unary.op == UnaryOp::Not ? "(not " : "(neg ";
            render(*unary.operand, out);
            out += ")";
            return;
        }
        case LogicalExprKind::Binary: {
            const auto& binary = static_cast<const LogicalBinary&>(expr);
            out += "(";
            out += binaryOpName(binary.op);
            out += " ";
            render(*binary.left, out);
            out += " ";
            render(*binary.right, out);
            out += ")";
            return;
        }
    }
}

} // namespace

std::string valueToString(const Value& value) {
    if (const auto* i = std::get_if<int32_t>(&value)) {
        return std::to_string(*i);
    }
    if (const auto* l = std::get_if<int64_t>(&value)) {
        return std::to_string(*l);
    }
    if (const auto* d = std::get_if<double>(&value)) {
        return doubleToString(*d);
    }
    if (const auto* b = std::get_if<bool>(&value)) {
        return *b ? "true" : "false";
    }
    return quote(std::get<std::string>(value));
}

LogicalLiteral::LogicalLiteral(Value v)
    : LogicalExpr(KIND, typeOf(v), lengthOf(v)), value(std::move(v)) {}

bool isArithmetic(BinaryOp op) {
    return op == BinaryOp::Add || op == BinaryOp::Sub || op == BinaryOp::Mul ||
           op == BinaryOp::Div;
}

bool isComparison(BinaryOp op) {
    return op == BinaryOp::Eq || op == BinaryOp::Ne || op == BinaryOp::Lt ||
           op == BinaryOp::Le || op == BinaryOp::Gt || op == BinaryOp::Ge;
}

ColumnType binaryResultType(BinaryOp op, ColumnType l, ColumnType r) {
    if (!isArithmetic(op)) {
        return ColumnType::BOOLEAN;
    }
    if (l == ColumnType::DOUBLE || r == ColumnType::DOUBLE) {
        return ColumnType::DOUBLE;
    }
    if (l == ColumnType::INT64 || r == ColumnType::INT64) {
        return ColumnType::INT64;
    }
    return ColumnType::INT32;
}

bool referencesColumns(const LogicalExpr& expr) {
    switch (expr.kind) {
        case LogicalExprKind::Literal:   return false;
        case LogicalExprKind::ColumnRef: return true;
        case LogicalExprKind::Unary:
            return referencesColumns(*static_cast<const LogicalUnary&>(expr).operand);
        case LogicalExprKind::Binary: {
            const auto& binary = static_cast<const LogicalBinary&>(expr);
            return referencesColumns(*binary.left) || referencesColumns(*binary.right);
        }
    }
    return false;
}

void collectColumns(const LogicalExpr& expr, std::set<ColumnId>& out) {
    switch (expr.kind) {
        case LogicalExprKind::Literal: return;
        case LogicalExprKind::ColumnRef:
            out.insert(static_cast<const LogicalColumnRef&>(expr).id);
            return;
        case LogicalExprKind::Unary:
            collectColumns(*static_cast<const LogicalUnary&>(expr).operand, out);
            return;
        case LogicalExprKind::Binary: {
            const auto& binary = static_cast<const LogicalBinary&>(expr);
            collectColumns(*binary.left, out);
            collectColumns(*binary.right, out);
            return;
        }
    }
}

void splitConjuncts(LogicalExprRef expr, std::vector<LogicalExprRef>& out) {
    if (expr == nullptr) {
        return;
    }
    if (expr->kind == LogicalExprKind::Binary) {
        auto& binary = static_cast<LogicalBinary&>(*expr);
        if (binary.op == BinaryOp::And) {
            LogicalExprRef left  = std::move(binary.left);
            LogicalExprRef right = std::move(binary.right);
            splitConjuncts(std::move(left), out);
            splitConjuncts(std::move(right), out);
            return;
        }
    }
    out.push_back(std::move(expr));
}

LogicalExprRef conjoin(std::vector<LogicalExprRef> conjuncts) {
    LogicalExprRef result;
    for (LogicalExprRef& conjunct : conjuncts) {
        result = result == nullptr
                     ? std::move(conjunct)
                     : std::make_unique<LogicalBinary>(BinaryOp::And, std::move(result),
                                                       std::move(conjunct));
    }
    return result;
}

std::string toString(const LogicalExpr& expr) {
    std::string out;
    render(expr, out);
    return out;
}

} // namespace planner
