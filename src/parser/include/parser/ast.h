// src/parser/include/parser/ast.h
#pragma once

#include "access_method/schema/column.h"
#include "parser/parse_error.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace parser {

// The syntax tree the parser produces and a later binder / logical planner consumes.
//
// It records what was WRITTEN, not what it means. Nothing here is resolved against a
// catalog: a ColumnRefExpr is just a name, an integer literal is always an int64 (the
// planner narrows it to the target column's type), and a table may not exist. Every
// node that can be the subject of a planner error carries the SourcePos it began at,
// so that error can still point into the SQL text.
//
// Names (tables, columns, aliases) keep exactly the case they were written in;
// the parser does no case folding. Keywords are case-insensitive, names are not.

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

// Deepest tree of operators the parser will build. It bounds the recursion of every
// later tree walk, including the destructor, so a hostile `1+1+1+...` cannot overflow
// the stack there.
inline constexpr std::size_t MAX_EXPRESSION_DEPTH = 1000;

// A tag rather than RTTI, matching AbstractPlanNode::type(): consumers switch on
// kind and static_cast, or use exprAs<T>() below.
enum class ExprKind { Literal, ColumnRef, Unary, Binary, Star, Call };

class Expr {
public:
    using Ref = std::unique_ptr<Expr>;

    virtual ~Expr() = default;

    Expr(const Expr&)            = delete;
    Expr& operator=(const Expr&) = delete;

    const ExprKind    kind;
    const SourcePos   pos;   // first token (leaves) or the operator token (unary/binary)
    const std::size_t depth; // height of the tree rooted here; a leaf has depth 1

protected:
    Expr(ExprKind k, SourcePos p, std::size_t d) : kind(k), pos(p), depth(d) {}
};

using ExprRef = Expr::Ref;

// 42, 1.5, 'text', TRUE. An integer is always int64_t, even if it would fit in 32
// bits. There is no NULL literal: the engine has no NULLs.
class LiteralExpr final : public Expr {
public:
    using Value = std::variant<int64_t, double, bool, std::string>;
    static constexpr ExprKind KIND = ExprKind::Literal;

    LiteralExpr(Value v, SourcePos p) : Expr(KIND, p, 1), value(std::move(v)) {}

    Value value;
};

// `column` or `table.column`. `table` is whatever qualifier was written, which may be
// a table name or an alias; the binder decides which.
class ColumnRefExpr final : public Expr {
public:
    static constexpr ExprKind KIND = ExprKind::ColumnRef;

    ColumnRefExpr(std::optional<std::string> t, std::string c, SourcePos p)
        : Expr(KIND, p, 1), table(std::move(t)), column(std::move(c)) {}

    std::optional<std::string> table;
    std::string                column;
};

// `*` or `table.*`. Only ever appears as a whole select item.
class StarExpr final : public Expr {
public:
    static constexpr ExprKind KIND = ExprKind::Star;

    StarExpr(std::optional<std::string> t, SourcePos p)
        : Expr(KIND, p, 1), table(std::move(t)) {}

    std::optional<std::string> table;
};

// Negate is unary minus on anything that is not a bare number: `-x`, `-(a + b)`.
// `-5` is folded into the literal -5 instead, so INT32/INT64 minimums round-trip.
enum class UnaryOp { Not, Negate };

class UnaryExpr final : public Expr {
public:
    static constexpr ExprKind KIND = ExprKind::Unary;

    UnaryExpr(UnaryOp o, ExprRef e, SourcePos p)
        : Expr(KIND, p, e->depth + 1), op(o), operand(std::move(e)) {}

    UnaryOp op;
    ExprRef operand;
};

enum class BinaryOp { Add, Sub, Mul, Div, Eq, Ne, Lt, Le, Gt, Ge, And, Or };

class BinaryExpr final : public Expr {
public:
    static constexpr ExprKind KIND = ExprKind::Binary;

    BinaryExpr(BinaryOp o, ExprRef l, ExprRef r, SourcePos p)
        : Expr(KIND, p, std::max(l->depth, r->depth) + 1),
          op(o), left(std::move(l)), right(std::move(r)) {}

    BinaryOp op;
    ExprRef  left;
    ExprRef  right;
};

// `name(arg)` or `name(*)`. The parser accepts any name; whether it is a function
// the engine has (COUNT, SUM, ...) is the binder's call. `arg` is null when `star`.
class CallExpr final : public Expr {
public:
    static constexpr ExprKind KIND = ExprKind::Call;

    CallExpr(std::string n, ExprRef a, bool s, SourcePos p)
        : Expr(KIND, p, (a ? a->depth : 1) + 1), name(std::move(n)), arg(std::move(a)), star(s) {}

    std::string name; // as written
    ExprRef     arg;
    bool        star;
};

// Downcasts `e` to T, or returns nullptr if it is some other kind of node.
template <typename T>
const T* exprAs(const Expr& e) {
    return e.kind == T::KIND ? static_cast<const T*>(&e) : nullptr;
}

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------

// A table named in FROM / JOIN, with its optional alias.
struct TableReference {
    std::string                name;
    std::optional<std::string> alias;
    SourcePos                  pos;
};

// `expr [AS alias]`, or a bare `*` / `t.*` (then `expr` is a StarExpr, alias is empty).
struct SelectItem {
    ExprRef                    expr;
    std::optional<std::string> alias;
};

// `FROM a, b` is a Cross join, as is `CROSS JOIN`; a bare `JOIN` means Inner.
enum class JoinType { Inner, Cross };

struct JoinClause {
    JoinType       type = JoinType::Inner;
    TableReference table;
    ExprRef        condition; // the ON expression; null for a Cross join
};

struct SelectStatement {
    bool                    distinct = false;
    std::vector<SelectItem> items;
    TableReference          from;
    std::vector<JoinClause> joins;
    ExprRef                 where; // null if absent
    std::vector<ExprRef>    group_by;
    ExprRef                 having; // null if absent
};

// INSERT INTO t VALUES (...), (...). Values are in the table's column order; an
// insert column list is not supported.
struct InsertStatement {
    std::string                       table;
    SourcePos                         table_pos; // of the table name
    std::vector<std::vector<ExprRef>> rows;
};

struct Assignment {
    std::string column;
    ExprRef     value;
    SourcePos   pos; // of the column name
};

struct UpdateStatement {
    std::string             table;
    SourcePos               table_pos; // of the table name
    std::vector<Assignment> assignments;
    ExprRef                 where; // null if absent
};

struct DeleteStatement {
    std::string table;
    SourcePos   table_pos; // of the table name
    ExprRef     where; // null if absent
};

// Column types are mapped onto the storage engine's access_method::Column as they are
// parsed, so the planner can pass `columns` straight to CreateTablePlanNode::create().
// Whether the names are unique or the lengths fit a page is the Schema's call, not
// the parser's.
struct CreateTableStatement {
    std::string                         table;
    SourcePos                           table_pos; // of the table name
    bool                                if_not_exists = false;
    std::vector<access_method::Column>  columns;
};

struct DropTableStatement {
    std::string table;
    SourcePos   table_pos; // of the table name
    bool        if_exists = false;
};

struct TransactionStatement {
    enum class Action { Begin, Commit, Rollback };
    Action action;
};

using Statement = std::variant<SelectStatement, InsertStatement, UpdateStatement,
                               DeleteStatement, CreateTableStatement, DropTableStatement,
                               TransactionStatement>;

// ---------------------------------------------------------------------------
// Debug rendering
// ---------------------------------------------------------------------------

// A compact S-expression, intended for logs and for asserting on a whole tree with
// one string compare in tests. The format is stable but is NOT SQL and is not meant
// to be parsed back. Examples:
//
//   a + 1 * 2                 (+ a (* 1 2))
//   NOT x AND y               (and (not x) y)
//   t.c <> 'it''s'            (<> t.c 'it''s')
//   SELECT a AS x FROM t u    (select (items (as a x)) (from (as t u)))
//   DELETE FROM t WHERE a=1   (delete t (where (= a 1)))
//   COUNT(*), SUM(x)          (call COUNT *), (call SUM x)
//
// Doubles always print with a '.' or exponent so they cannot be mistaken for ints.
std::string toString(const Expr& expr);
std::string toString(const Statement& statement);

// "INT32", "VARCHAR", ... for a column type.
const char* columnTypeName(access_method::ColumnType type);

} // namespace parser
