// src/client/include/client/render.h
#pragma once

#include "client/types.h"

#include <string>
#include <vector>

namespace client {

// Pure text formatting for what the REPL prints; nothing here touches a terminal or the
// network, so all of it is unit-tested.

// A result as an aligned table in the style of psql:
//
//    id | name
//   ----+-------
//     1 | Alice
//     2 | Bob
//   (2 rows)
//
// Numeric columns are right-aligned, the rest left-aligned. Width is measured in
// characters, not bytes, so UTF-8 text lines up. Newlines and tabs inside a value are
// shown as \n and \t so one row stays one line.
std::string renderTable(const std::vector<Column>&                   columns,
                        const std::vector<std::vector<std::string>>& rows);

// What the REPL prints after a statement succeeds: a table plus a footer for a SELECT,
// "INSERT 3 (1.2 ms)" for a data change, "CREATE TABLE (0.4 ms)" for the rest. A
// truncated result and a warning are called out.
std::string renderResult(const ResultSet& result);

// The error, with a caret under the offending column when the server knows where it is:
//
//   Error (parse): expected FROM
//   LINE 1: SELECT * FORM t
//                    ^
//
// `sql` is the text that was sent, since the position is relative to it.
std::string renderError(const StatementError& error, const std::string& sql);

// "customers (id INT32, name VARCHAR(20))", one line per table, or a note if there are
// none.
std::string renderTableList(const std::vector<TableDescription>& tables);

// One table's columns as a name/type table.
std::string renderTableDescription(const TableDescription& table);

// "12.3 ms" / "1.23 s": the precision shrinks as the number grows.
std::string formatDuration(double milliseconds);

} // namespace client
