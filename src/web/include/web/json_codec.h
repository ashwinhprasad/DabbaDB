// src/web/include/web/json_codec.h
#pragma once

#include "client/types.h"

#include <nlohmann/json.hpp>

#include <string>

namespace web {

// client:: types as JSON. Every cell value is a string, exactly as the client decoded it,
// so an INT64 never passes through a JavaScript number.

// {"name", "type", "length", "numeric", "type_text"}   type_text is e.g. "VARCHAR(20)"
nlohmann::json toJson(const client::Column& column);

// {"command_tag", "columns": [...], "rows": [[string...]...], "total_rows", "truncated",
//  "rows_affected", "elapsed_ms", "warning"}
nlohmann::json toJson(const client::ResultSet& result);

// {"stage", "code", "message"} plus "line" and "column" (1-based) when the server knows
// where in the SQL the problem is.
nlohmann::json toJson(const client::StatementError& error);

// {"table_id", "name", "file_name", "columns": [{"ordinal" (0-based), ...column}...]}
nlohmann::json toJson(const client::TableDescription& table);

// An error that is not about a statement: stage is "request" (malformed call) or
// "transport" (the database server cannot be reached).
nlohmann::json errorJson(const std::string& stage, const std::string& code, const std::string& message);

// Serializes `value`. Text that is not valid UTF-8 (a CHAR column can hold any bytes)
// is replaced rather than thrown on.
std::string dump(const nlohmann::json& value);

} // namespace web
