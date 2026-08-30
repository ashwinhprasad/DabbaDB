// src/access_method/schema/include/access_method/schema/column.h
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace access_method {

// Fixed-size types only for now; variable-length values are future work.
enum class ColumnType : uint8_t {
    INT32,
    INT64,
    DOUBLE,
    BOOLEAN,
    CHAR, // fixed-width byte string, width given by Column::length
};

// Column names are persisted in a fixed-width slot on the table header page
// (see table_heap.h), so a name longer than this is rejected by Schema::create.
inline constexpr std::size_t MAX_COLUMN_NAME_LENGTH = 31;

struct Column {
    std::string name;
    ColumnType  type;

    // Byte width of a CHAR column's value. Must be 0 for every other type,
    // which carries its width implicitly (see sizeInBytes()).
    uint32_t length = 0;

    // Serialized byte width of one value of this column.
    uint32_t sizeInBytes() const {
        switch (type) {
            case ColumnType::INT32:   return 4;
            case ColumnType::INT64:   return 8;
            case ColumnType::DOUBLE:  return 8;
            case ColumnType::BOOLEAN: return 1;
            case ColumnType::CHAR:    return length;
        }
        return 0; // unreachable for a valid ColumnType
    }
};

} // namespace access_method
