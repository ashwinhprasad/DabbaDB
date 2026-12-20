// playground/backend/src/json_codec.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/common/result.h"

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>

namespace playground {

using json = nlohmann::json;

// A failure while decoding or building a plan, tagged with the plan node that caused
// it so the UI can highlight it.
//
// The engine itself never throws (it returns storage::Result). Exceptions are used
// only inside this HTTP boundary layer, where unwinding out of a deeply recursive
// JSON walk is far less noisy than threading a Result through every helper. They
// never cross into the engine, and handlers always catch them.
struct PlanError : std::runtime_error {
    PlanError(std::string code, const std::string& message, std::string node_id = {})
        : std::runtime_error(message), code(std::move(code)), node_id(std::move(node_id)) {}

    std::string code;
    std::string node_id; // empty when the error is not attributable to one node
};

// "TypeMismatch", "TableNotFound", ... -- the engine's Error::Code as a string.
const char* errorCodeName(storage::Error::Code code);

// Throws PlanError tagged with node_id if the result is an error.
template <typename T>
T unwrap(storage::Result<T>&& result, const std::string& node_id) {
    if (result.isErr()) {
        throw PlanError(errorCodeName(result.error().code), result.error().message, node_id);
    }
    return result.take();
}

const char*                 columnTypeName(access_method::ColumnType type);
access_method::ColumnType   parseColumnType(const std::string& name, const std::string& node_id);

// {"name","type","length"} for each column.
json schemaToJson(const access_method::Schema& schema);

// Decodes one JSON value as the given column type. INT64 and DOUBLE also accept a
// numeric string, since JSON numbers cannot carry an int64 exactly.
access_method::Value decodeValue(const json& value, access_method::ColumnType type,
                                 const std::string& node_id, const std::string& what);

// INT64 is emitted as a string (see above); non-finite doubles as "NaN"/"Infinity".
json encodeValue(const access_method::Value& value, access_method::ColumnType type);

json errorToJson(const PlanError& error);

} // namespace playground
