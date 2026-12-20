// src/planner/include/planner/logical_expr.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace planner {

// The scalar expressions of a logical plan: what the binder's output and the logical
// plan nodes carry.
//
// Unlike the parser's Expr, every node is typed and every column reference is resolved.
// Unlike execution::AbstractExpression, a column reference is NOT an ordinal into some
// child's schema. It names the base-table column it reads (ColumnId), so an expression
// stays valid when a rewrite moves it to a different place in the tree. Turning a
// ColumnId into a position in a particular child's output is the physical planner's
// job (see LogicalColumn::source).

// Which numeric / boolean / string family a type belongs to. Only values of the same
// category are comparable; within Numeric, INT32 < INT64 < DOUBLE is the promotion order.
enum class TypeCategory { Numeric, Boolean, String };

TypeCategory categoryOf(access_method::ColumnType type);
bool         isInteger(access_method::ColumnType type);

// The type of a Value alternative (int32 -> INT32, string -> VARCHAR, ...).
access_method::ColumnType typeOf(const access_method::Value& value);

// A column of a base table, as the n-th table of a statement's FROM list (0-based,
// the order the tables are written in) and its ordinal within that table.
struct ColumnId {
    std::size_t relation = 0;
    std::size_t ordinal  = 0;

    bool operator==(const ColumnId&) const = default;
    auto operator<=>(const ColumnId&) const = default; // so it can key a std::set
};

enum class LogicalExprKind { Literal, ColumnRef, Unary, Binary };

class LogicalExpr {
public:
    using Ref = std::unique_ptr<LogicalExpr>;

    virtual ~LogicalExpr() = default;

    LogicalExpr(const LogicalExpr&)            = delete;
    LogicalExpr& operator=(const LogicalExpr&) = delete;

    const LogicalExprKind           kind;
    const access_method::ColumnType type;   // the type this expression evaluates to
    const uint32_t                  length; // CHAR/VARCHAR width; 0 for other types

protected:
    LogicalExpr(LogicalExprKind k, access_method::ColumnType t, uint32_t l)
        : kind(k), type(t), length(l) {}
};

using LogicalExprRef = LogicalExpr::Ref;

// A constant. Its type follows the Value alternative: an integer literal that fits in 32
// bits is INT32 and any other is INT64 (as in PostgreSQL), so `id + 1` stays INT32 when
// `id` is. A string literal is VARCHAR as long as the string.
class LogicalLiteral final : public LogicalExpr {
public:
    static constexpr LogicalExprKind KIND = LogicalExprKind::Literal;

    explicit LogicalLiteral(access_method::Value v);

    access_method::Value value;
};

class LogicalColumnRef final : public LogicalExpr {
public:
    static constexpr LogicalExprKind KIND = LogicalExprKind::ColumnRef;

    LogicalColumnRef(ColumnId c, std::string q, std::string n,
                     access_method::ColumnType t, uint32_t l)
        : LogicalExpr(KIND, t, l), id(c), qualifier(std::move(q)), name(std::move(n)) {}

    ColumnId    id;
    std::string qualifier; // the table name or alias it was resolved through
    std::string name;
};

enum class UnaryOp { Not, Negate };

class LogicalUnary final : public LogicalExpr {
public:
    static constexpr LogicalExprKind KIND = LogicalExprKind::Unary;

    LogicalUnary(UnaryOp o, LogicalExprRef e)
        : LogicalExpr(KIND, o == UnaryOp::Not ? access_method::ColumnType::BOOLEAN : e->type,
                      0),
          op(o), operand(std::move(e)) {}

    UnaryOp        op;
    LogicalExprRef operand;
};

enum class BinaryOp { Add, Sub, Mul, Div, Eq, Ne, Lt, Le, Gt, Ge, And, Or };

bool isArithmetic(BinaryOp op);
bool isComparison(BinaryOp op);

// The type `l op r` evaluates to: BOOLEAN for comparisons and connectives, and for
// arithmetic the wider operand type (DOUBLE > INT64 > INT32). The operands must already
// be type-checked.
access_method::ColumnType binaryResultType(BinaryOp op, access_method::ColumnType l,
                                           access_method::ColumnType r);

class LogicalBinary final : public LogicalExpr {
public:
    static constexpr LogicalExprKind KIND = LogicalExprKind::Binary;

    LogicalBinary(BinaryOp o, LogicalExprRef l, LogicalExprRef r)
        : LogicalExpr(KIND, binaryResultType(o, l->type, r->type), 0),
          op(o), left(std::move(l)), right(std::move(r)) {}

    BinaryOp       op;
    LogicalExprRef left;
    LogicalExprRef right;
};

// Downcasts `e` to T, or returns nullptr if it is some other kind of node.
template <typename T>
const T* exprAs(const LogicalExpr& e) {
    return e.kind == T::KIND ? static_cast<const T*>(&e) : nullptr;
}

// A value rendered the way literals print in toString(): ints as-is, doubles always with
// a '.' or exponent, bools as true/false, strings single-quoted with '' escaping.
std::string valueToString(const access_method::Value& value);

// True if any column reference occurs in the tree.
bool referencesColumns(const LogicalExpr& expr);

// Adds the id of every column reference in the tree to `out`.
void collectColumns(const LogicalExpr& expr, std::set<ColumnId>& out);

// Splits `expr` on its top-level ANDs and appends the pieces to `out`, in order. It never
// looks inside OR or NOT. Consumes `expr`; a null `expr` adds nothing.
void splitConjuncts(LogicalExprRef expr, std::vector<LogicalExprRef>& out);

// The inverse of splitConjuncts: `a AND b AND c` as a left-deep chain, or null if
// `conjuncts` is empty.
LogicalExprRef conjoin(std::vector<LogicalExprRef> conjuncts);

// A compact S-expression, in the style of parser::toString(Expr), for logs and for
// asserting on a whole tree with one string compare in tests:
//
//   u.id + 1 > 5     (> (+ u.id 1) 5)
//   NOT a            (not a)
//
// Columns print as `qualifier.name`. The format is not SQL and not meant to be parsed.
std::string toString(const LogicalExpr& expr);

} // namespace planner
