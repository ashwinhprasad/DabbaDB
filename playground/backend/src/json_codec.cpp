// playground/backend/src/json_codec.cpp
#include "json_codec.h"

#include <cmath>
#include <cstdint>
#include <limits>

namespace playground {

using access_method::ColumnType;
using access_method::Value;
using storage::Error;

const char* errorCodeName(Error::Code code) {
    switch (code) {
        case Error::Code::FileOpenFailed:         return "FileOpenFailed";
        case Error::Code::ReadFailed:             return "ReadFailed";
        case Error::Code::WriteFailed:            return "WriteFailed";
        case Error::Code::InvalidPageNumber:      return "InvalidPageNumber";
        case Error::Code::InvalidPageContent:     return "InvalidPageContent";
        case Error::Code::SeekFailed:             return "SeekFailed";
        case Error::Code::BufferPoolFull:         return "BufferPoolFull";
        case Error::Code::InvalidLogicalPageId:   return "InvalidLogicalPageId";
        case Error::Code::PageNotAllocated:       return "PageNotAllocated";
        case Error::Code::DirectoryCorrupted:     return "DirectoryCorrupted";
        case Error::Code::OutOfSpace:             return "OutOfSpace";
        case Error::Code::SchemaInvalid:          return "SchemaInvalid";
        case Error::Code::RecordTooLarge:         return "RecordTooLarge";
        case Error::Code::RecordNotFound:         return "RecordNotFound";
        case Error::Code::TableCorrupted:         return "TableCorrupted";
        case Error::Code::InvalidRow:             return "InvalidRow";
        case Error::Code::TableNotFound:          return "TableNotFound";
        case Error::Code::DuplicateTable:         return "DuplicateTable";
        case Error::Code::CatalogCorrupted:       return "CatalogCorrupted";
        case Error::Code::Internal:               return "Internal";
        case Error::Code::TypeMismatch:           return "TypeMismatch";
        case Error::Code::ColumnNotFound:         return "ColumnNotFound";
        case Error::Code::PlanInvalid:            return "PlanInvalid";
        case Error::Code::ExecutorNotInitialized: return "ExecutorNotInitialized";
    }
    return "Unknown";
}

const char* columnTypeName(ColumnType type) {
    switch (type) {
        case ColumnType::INT32:   return "INT32";
        case ColumnType::INT64:   return "INT64";
        case ColumnType::DOUBLE:  return "DOUBLE";
        case ColumnType::BOOLEAN: return "BOOLEAN";
        case ColumnType::CHAR:    return "CHAR";
        case ColumnType::VARCHAR: return "VARCHAR";
    }
    return "UNKNOWN";
}

ColumnType parseColumnType(const std::string& name, const std::string& node_id) {
    for (ColumnType type : {ColumnType::INT32, ColumnType::INT64, ColumnType::DOUBLE,
                            ColumnType::BOOLEAN, ColumnType::CHAR, ColumnType::VARCHAR}) {
        if (name == columnTypeName(type)) {
            return type;
        }
    }
    throw PlanError("PlanInvalid", "Unknown column type '" + name + "'", node_id);
}

json schemaToJson(const access_method::Schema& schema) {
    json columns = json::array();
    for (const auto& column : schema.columns()) {
        columns.push_back({{"name", column.name},
                           {"type", columnTypeName(column.type)},
                           {"length", column.length}});
    }
    return columns;
}

namespace {

[[noreturn]] void badValue(const std::string& what, const std::string& expected,
                           const std::string& node_id) {
    throw PlanError("TypeMismatch", what + " must be " + expected, node_id);
}

int64_t parseInteger(const json& value, const std::string& what, const std::string& node_id) {
    if (value.is_number_integer()) {
        return value.get<int64_t>();
    }
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        try {
            std::size_t used = 0;
            const long long parsed = std::stoll(text, &used);
            if (used == text.size()) {
                return parsed;
            }
        } catch (const std::exception&) {
        }
    }
    badValue(what, "an integer", node_id);
}

double parseDouble(const json& value, const std::string& what, const std::string& node_id) {
    if (value.is_number()) {
        return value.get<double>();
    }
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        try {
            std::size_t used = 0;
            const double parsed = std::stod(text, &used);
            if (used == text.size()) {
                return parsed;
            }
        } catch (const std::exception&) {
        }
    }
    badValue(what, "a number", node_id);
}

} // namespace

Value decodeValue(const json& value, ColumnType type, const std::string& node_id,
                  const std::string& what) {
    switch (type) {
        case ColumnType::INT32: {
            const int64_t parsed = parseInteger(value, what, node_id);
            if (parsed < std::numeric_limits<int32_t>::min()
                || parsed > std::numeric_limits<int32_t>::max()) {
                badValue(what, "within the INT32 range", node_id);
            }
            return Value{static_cast<int32_t>(parsed)};
        }
        case ColumnType::INT64:
            return Value{parseInteger(value, what, node_id)};
        case ColumnType::DOUBLE:
            return Value{parseDouble(value, what, node_id)};
        case ColumnType::BOOLEAN:
            if (!value.is_boolean()) {
                badValue(what, "true or false", node_id);
            }
            return Value{value.get<bool>()};
        case ColumnType::CHAR:
        case ColumnType::VARCHAR:
            if (!value.is_string()) {
                badValue(what, "a string", node_id);
            }
            return Value{value.get<std::string>()};
    }
    badValue(what, "a known type", node_id);
}

json encodeValue(const Value& value, ColumnType type) {
    (void)type;
    return std::visit(
        [](const auto& v) -> json {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, int64_t>) {
                return std::to_string(v);
            } else if constexpr (std::is_same_v<T, double>) {
                if (std::isfinite(v)) {
                    return v;
                }
                return std::isnan(v) ? "NaN" : (v > 0 ? "Infinity" : "-Infinity");
            } else {
                return v;
            }
        },
        value);
}

json errorToJson(const PlanError& error) {
    json out = {{"code", error.code}, {"message", error.what()}};
    if (!error.node_id.empty()) {
        out["nodeId"] = error.node_id;
    }
    return out;
}

} // namespace playground
