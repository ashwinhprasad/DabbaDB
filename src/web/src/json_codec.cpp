// src/web/src/json_codec.cpp
#include "web/json_codec.h"

namespace web {

using nlohmann::json;

json toJson(const client::Column& column) {
    return json{
        {"name", column.name},
        {"type", column.type},
        {"length", column.length},
        {"numeric", column.numeric},
        {"type_text", column.typeText()},
    };
}

json toJson(const client::ResultSet& result) {
    json columns = json::array();
    for (const auto& column : result.columns) {
        columns.push_back(toJson(column));
    }
    return json{
        {"command_tag", result.command_tag},
        {"columns", std::move(columns)},
        {"rows", result.rows},
        {"total_rows", result.total_rows},
        {"truncated", result.truncated},
        {"rows_affected", result.rows_affected},
        {"elapsed_ms", result.elapsed_ms},
        {"warning", result.warning},
        {"transaction_id", std::to_string(result.transaction_id)},
        {"transaction_state", result.transaction_state},
    };
}

json toJson(const client::StatementError& error) {
    json out{
        {"stage", error.stage},
        {"code", error.code},
        {"message", error.message},
        {"transaction_id", std::to_string(error.transaction_id)},
        {"transaction_state", error.transaction_state},
    };
    if (error.has_position) {
        out["line"]   = error.line;
        out["column"] = error.column;
    }
    return out;
}

json toJson(const client::TableDescription& table) {
    json columns = json::array();
    std::size_t ordinal = 0;
    for (const auto& column : table.columns) {
        json entry = toJson(column);
        entry["ordinal"] = ordinal++;
        columns.push_back(std::move(entry));
    }
    return json{
        {"table_id", table.table_id},
        {"name", table.name},
        {"file_name", table.file_name},
        {"columns", std::move(columns)},
    };
}

json errorJson(const std::string& stage, const std::string& code, const std::string& message) {
    return json{{"stage", stage}, {"code", code}, {"message", message}};
}

std::string dump(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

} // namespace web
