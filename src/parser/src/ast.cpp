// src/parser/src/ast.cpp
#include "parser/ast.h"

#include <charconv>
#include <cmath>
#include <string>

namespace parser {

namespace {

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
    auto [end, ec] = std::to_chars(buffer, buffer + sizeof buffer, d); // shortest round-trip
    std::string out(buffer, end);
    if (out.find_first_of(".e") == std::string::npos) {
        out += ".0";
    }
    return out;
}

void render(const Expr& expr, std::string& out) {
    switch (expr.kind) {
        case ExprKind::Literal: {
            const auto& value = static_cast<const LiteralExpr&>(expr).value;
            if (const auto* i = std::get_if<int64_t>(&value)) {
                out += std::to_string(*i);
            } else if (const auto* d = std::get_if<double>(&value)) {
                out += doubleToString(*d);
            } else if (const auto* b = std::get_if<bool>(&value)) {
                out += *b ? "true" : "false";
            } else {
                out += quote(std::get<std::string>(value));
            }
            return;
        }
        case ExprKind::ColumnRef: {
            const auto& ref = static_cast<const ColumnRefExpr&>(expr);
            if (ref.table) {
                out += *ref.table + ".";
            }
            out += ref.column;
            return;
        }
        case ExprKind::Star: {
            const auto& star = static_cast<const StarExpr&>(expr);
            if (star.table) {
                out += *star.table + ".";
            }
            out += "*";
            return;
        }
        case ExprKind::Call: {
            const auto& call = static_cast<const CallExpr&>(expr);
            out += "(call " + call.name + " ";
            if (call.star) {
                out += "*";
            } else {
                render(*call.arg, out);
            }
            out += ")";
            return;
        }
        case ExprKind::Unary: {
            const auto& unary = static_cast<const UnaryExpr&>(expr);
            out += unary.op == UnaryOp::Not ? "(not " : "(neg ";
            render(*unary.operand, out);
            out += ")";
            return;
        }
        case ExprKind::Binary: {
            const auto& binary = static_cast<const BinaryExpr&>(expr);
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

std::string renderTable(const TableReference& table) {
    if (table.alias) {
        return "(as " + table.name + " " + *table.alias + ")";
    }
    return table.name;
}

std::string renderWhere(const ExprRef& where) {
    return where ? " (where " + toString(*where) + ")" : "";
}

std::string renderSelect(const SelectStatement& s) {
    std::string out = s.distinct ? "(select distinct (items" : "(select (items";
    for (const SelectItem& item : s.items) {
        out += " ";
        if (item.alias) {
            out += "(as " + toString(*item.expr) + " " + *item.alias + ")";
        } else {
            out += toString(*item.expr);
        }
    }
    out += ") (from " + renderTable(s.from) + ")";
    for (const JoinClause& join : s.joins) {
        if (join.type == JoinType::Cross) {
            out += " (cross-join " + renderTable(join.table) + ")";
        } else {
            out += " (inner-join " + renderTable(join.table) + " " + toString(*join.condition) + ")";
        }
    }
    out += renderWhere(s.where);
    if (!s.group_by.empty()) {
        out += " (group-by";
        for (const ExprRef& key : s.group_by) {
            out += " " + toString(*key);
        }
        out += ")";
    }
    if (s.having) {
        out += " (having " + toString(*s.having) + ")";
    }
    return out + ")";
}

std::string renderInsert(const InsertStatement& s) {
    std::string out = "(insert " + s.table;
    for (const auto& row : s.rows) {
        out += " (row";
        for (const ExprRef& value : row) {
            out += " " + toString(*value);
        }
        out += ")";
    }
    return out + ")";
}

std::string renderUpdate(const UpdateStatement& s) {
    std::string out = "(update " + s.table;
    for (const Assignment& a : s.assignments) {
        out += " (set " + a.column + " " + toString(*a.value) + ")";
    }
    return out + renderWhere(s.where) + ")";
}

std::string renderCreate(const CreateTableStatement& s) {
    std::string out = s.if_not_exists ? "(create-table if-not-exists " : "(create-table ";
    out += s.table;
    for (const auto& column : s.columns) {
        out += " (" + column.name + " " + columnTypeName(column.type);
        if (column.type == access_method::ColumnType::CHAR ||
            column.type == access_method::ColumnType::VARCHAR) {
            out += " " + std::to_string(column.length);
        }
        out += ")";
    }
    return out + ")";
}

} // namespace

const char* columnTypeName(access_method::ColumnType type) {
    switch (type) {
        case access_method::ColumnType::INT32:   return "INT32";
        case access_method::ColumnType::INT64:   return "INT64";
        case access_method::ColumnType::DOUBLE:  return "DOUBLE";
        case access_method::ColumnType::BOOLEAN: return "BOOLEAN";
        case access_method::ColumnType::CHAR:    return "CHAR";
        case access_method::ColumnType::VARCHAR: return "VARCHAR";
    }
    return "?";
}

std::string toString(const Expr& expr) {
    std::string out;
    render(expr, out);
    return out;
}

std::string toString(const Statement& statement) {
    struct Visitor {
        std::string operator()(const SelectStatement& s) const { return renderSelect(s); }
        std::string operator()(const InsertStatement& s) const { return renderInsert(s); }
        std::string operator()(const UpdateStatement& s) const { return renderUpdate(s); }
        std::string operator()(const DeleteStatement& s) const {
            return "(delete " + s.table + renderWhere(s.where) + ")";
        }
        std::string operator()(const CreateTableStatement& s) const { return renderCreate(s); }
        std::string operator()(const TransactionStatement& s) const {
            using Action = TransactionStatement::Action;
            return s.action == Action::Begin ? "(begin)" : s.action == Action::Commit ? "(commit)" : "(rollback)";
        }
        std::string operator()(const DropTableStatement& s) const {
            return std::string("(drop-table ") + (s.if_exists ? "if-exists " : "") + s.table + ")";
        }
    };
    return std::visit(Visitor{}, statement);
}

} // namespace parser
