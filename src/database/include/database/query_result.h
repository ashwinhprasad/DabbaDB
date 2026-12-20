// src/database/include/database/query_result.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "parser/parse_error.h"
#include "storage/common/result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace db {

// Which step of the pipeline a statement failed in.
enum class Stage {
    Parse,    // not valid SQL
    Bind,     // names / types do not check out against the catalog
    Plan,     // valid, but the engine cannot turn it into a plan (e.g. DROP TABLE)
    Execute,  // failed while running
    Internal, // an exception escaped the engine: a bug
};

const char* stageName(Stage stage);

// "TableNotFound", "BufferPoolFull", ... for a storage error code.
const char* errorCodeName(storage::Error::Code code);

struct QueryError {
    Stage       stage = Stage::Internal;
    std::string code;    // stable enough to match on, e.g. "TableNotFound"
    std::string message; // does not include the position; see `pos`

    // Where in the SQL text the problem is, when the failing step knows.
    std::optional<parser::SourcePos> pos;
    uint64_t transaction_id = 0;
    std::string transaction_state;
};

struct QueryResult {
    // "SELECT", "INSERT", "UPDATE", "DELETE", "CREATE TABLE" or "DROP TABLE".
    std::string command_tag;

    // SELECT only.
    std::vector<access_method::Column> columns;
    std::vector<access_method::Row>    rows;       // cut off at Options::max_result_rows
    uint64_t                           total_rows = 0; // before the cut
    bool                               truncated  = false;

    // INSERT / UPDATE / DELETE only.
    int64_t rows_affected = 0;

    double elapsed_ms = 0;

    // The statement ran, but something around it failed (e.g. the flush to disk).
    std::string warning;
    uint64_t transaction_id = 0;
    std::string transaction_state;
};

using QueryOutcome = std::variant<QueryResult, QueryError>;

inline bool isOk(const QueryOutcome& outcome) { return std::holds_alternative<QueryResult>(outcome); }

} // namespace db
