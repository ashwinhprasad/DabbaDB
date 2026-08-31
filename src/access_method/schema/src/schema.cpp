// src/access_method/schema/src/schema.cpp
#include "access_method/schema/schema.h"

#include <unordered_set>

namespace access_method {

using storage::Error;
using storage::Result;

Result<Schema> Schema::create(std::vector<Column> columns) {
    if (columns.empty()) {
        return Result<Schema>::err(Error::schemaInvalid("A schema needs at least one column"));
    }

    std::unordered_set<std::string> seen_names;
    for (const auto& column : columns) {
        if (column.name.empty() || column.name.size() > MAX_COLUMN_NAME_LENGTH) {
            return Result<Schema>::err(Error::schemaInvalid(
                "Column name '" + column.name + "' is empty or longer than "
                + std::to_string(MAX_COLUMN_NAME_LENGTH) + " characters"));
        }
        if (!seen_names.insert(column.name).second) {
            return Result<Schema>::err(
                Error::schemaInvalid("Duplicate column name '" + column.name + "'"));
        }
        if ((column.type == ColumnType::CHAR || column.type == ColumnType::VARCHAR)
            && column.length == 0) {
            return Result<Schema>::err(Error::schemaInvalid(
                "CHAR/VARCHAR column '" + column.name + "' must have a nonzero length"));
        }
        if (column.type != ColumnType::CHAR && column.type != ColumnType::VARCHAR
            && column.length != 0) {
            return Result<Schema>::err(Error::schemaInvalid(
                "Column '" + column.name + "' is not CHAR/VARCHAR but declares a nonzero length"));
        }
    }

    Schema schema;
    schema.columns_ = std::move(columns);
    schema.offsets_.reserve(schema.columns_.size());
    
    uint32_t offset = 0;
    for (const auto& column : schema.columns_) {
        schema.offsets_.push_back(offset);
        offset += column.sizeInBytes();
        if (column.isVariableLength()) {
            schema.has_variable_length_columns_ = true;
        }
    }
    schema.row_size_ = offset;

    return Result<Schema>::ok(std::move(schema));
}

std::optional<std::size_t> Schema::indexOf(const std::string& name) const {
    for (std::size_t index = 0; index < columns_.size(); ++index) {
        if (columns_[index].name == name) {
            return index;
        }
    }
    return std::nullopt;
}

} // namespace access_method
