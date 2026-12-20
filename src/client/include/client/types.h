// src/client/include/client/types.h
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace client {

// What the client knows about a server's reply, already decoded: values are text, ready
// to print. The client deliberately shares no types with the engine; the wire protocol
// (proto/dabbadb.proto) is the only contract between them.

struct Column {
    std::string name;
    std::string type;     // "INT32", "VARCHAR", ...
    uint32_t    length = 0; // CHAR / VARCHAR width; 0 otherwise
    bool        numeric = false; // right-aligned when printed

    // "VARCHAR(20)", or just "INT32".
    std::string typeText() const {
        return length > 0 ? type + "(" + std::to_string(length) + ")" : type;
    }
};

struct ResultSet {
    std::string command_tag; // "SELECT", "INSERT", ...

    std::vector<Column>                   columns;
    std::vector<std::vector<std::string>> rows;
    uint64_t                              total_rows = 0; // before the server cut the response off
    bool                                  truncated  = false;

    int64_t rows_affected = 0;
    double  elapsed_ms    = 0;
    std::string warning;
    uint64_t transaction_id = 0;
    std::string transaction_state;
};

// The server understood the request, but the statement failed.
struct StatementError {
    std::string stage;   // "parse", "bind", "plan", "execute" or "internal"
    std::string code;    // "TableNotFound", ...
    std::string message;

    // 1-based; only meaningful when has_position.
    bool        has_position = false;
    std::size_t line         = 0;
    std::size_t column       = 0;
    uint64_t transaction_id = 0;
    std::string transaction_state;
};

using ExecuteOutcome = std::variant<ResultSet, StatementError>;

struct TableDescription {
    std::string         name;
    std::vector<Column> columns;

    // Where the catalog keeps the table: its id and backing file.
    int64_t     table_id = 0;
    std::string file_name;
};

// Everything the catalog reports: the registered tables, and the catalog's own tables
// (dabbadb_tables, dabbadb_columns), which are never among the registered ones.
struct CatalogListing {
    std::vector<TableDescription> tables;
    std::vector<TableDescription> system_tables;
};

// A value or a transport-level failure (cannot reach the server, connection lost, ...).
// A statement the server rejected is NOT a failed Reply: see StatementError.
template <typename T>
class Reply {
public:
    static Reply ok(T value) {
        Reply r;
        r.value_ = std::move(value);
        return r;
    }
    static Reply err(std::string message) {
        Reply r;
        r.error_ = std::move(message);
        return r;
    }

    bool isOk() const { return value_.has_value(); }

    // Call isOk() before using these.
    const T&           value() const { return *value_; }
    T&&                take() { return std::move(*value_); }
    const std::string& error() const { return error_; }

private:
    std::optional<T> value_;
    std::string      error_;
};

} // namespace client
