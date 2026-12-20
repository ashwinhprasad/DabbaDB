// src/parser/include/parser/parser.h
#pragma once

#include "parser/ast.h"
#include "parser/parse_error.h"

#include <string_view>

namespace parser {

// How deeply parentheses and prefix operators (NOT, unary minus) may nest. Each level
// costs several stack frames of recursive descent, so this is what keeps
// `((((((...` from overflowing the stack. Binary-operator chains are parsed in a loop
// and are bounded by MAX_EXPRESSION_DEPTH (ast.h) instead.
inline constexpr std::size_t MAX_NESTING_DEPTH = 200;

// Parses exactly one SQL statement:
//
//   SELECT [DISTINCT] item {, item}
//     FROM table [[AS] alias]
//     { , table [[AS] alias]
//     | [INNER] JOIN table [[AS] alias] ON expr
//     | CROSS JOIN table [[AS] alias] }
//     [WHERE expr]
//     [GROUP BY expr {, expr}]
//     [HAVING expr]
//   INSERT INTO table VALUES (expr {, expr}) {, (expr {, expr})}
//   UPDATE table SET column = expr {, column = expr} [WHERE expr]
//   DELETE FROM table [WHERE expr]
//   CREATE TABLE [IF NOT EXISTS] table (column type {, column type})
//   DROP TABLE [IF EXISTS] table
//
// where `item` is `*`, `table.*` or `expr [[AS] alias]`, and `type` is one of
// INT / INTEGER / INT32, BIGINT / INT64, DOUBLE / FLOAT / REAL, BOOL / BOOLEAN,
// CHAR(n), VARCHAR(n). A trailing ';' is allowed; any other text after the statement
// is an error.
//
// Expressions, loosest-binding first: OR, AND, NOT, comparison (= <> != < <= > >=,
// which do not chain), + -, * /, unary -, then literals, column references,
// calls `name(expr)` / `name(*)` and parenthesised expressions. Any call name is
// accepted; the binder decides which are real functions.
//
// Deliberately NOT supported, each rejected with an error that names it: NULL and
// IS NULL, ORDER BY / LIMIT / OFFSET, outer joins, UNION, IN /
// LIKE / BETWEEN, INSERT with a column list or a SELECT, and column constraints.
//
// The parser checks syntax only. Names are not resolved, types are not checked, and
// duplicate column names are not detected; that is the binder's and the Schema's job.
ParseResult<Statement> parse(std::string_view sql);

// Parses `sql` as a single standalone expression (no trailing ';'). Mainly a seam for
// tests and for tools that want to evaluate an expression without a statement.
ParseResult<ExprRef> parseExpression(std::string_view sql);

} // namespace parser
