// src/access_method/schema/include/access_method/schema/schema.h
#pragma once

#include "access_method/schema/column.h"
#include "storage/common/result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace access_method {

// The column layout of a table: names, types, and the packed byte offset of
// each column within a serialized row. Immutable once created.
class Schema {
public:
    // Default-constructs into an empty (zero columns) schema so that
    // Result<Schema>::ok()/err() can value-initialize it; use create() to get
    // a real, validated schema.
    Schema() = default;

    // Validates the column list and computes packed offsets. Rejects: an empty
    // column list, a duplicate or oversized column name, a CHAR column with
    // length == 0, or a non-CHAR column with a nonzero length.
    static storage::Result<Schema> create(std::vector<Column> columns);

    const std::vector<Column>& columns() const { return columns_; }
    std::size_t                columnCount() const { return columns_.size(); }

    // Ordinal position of the column named `name`, or nullopt if this schema has
    // no such column. A linear scan over columns(): schemas are small (bounded by
    // what fits on one table header page, ~101 columns) and callers resolve names
    // once, when a query plan is built, never once per row.
    //
    // Returns std::optional rather than storage::Result so that Schema stays free
    // of execution-layer error codes; callers turn nullopt into
    // Error::columnNotFound with their own context.
    std::optional<std::size_t> indexOf(const std::string& name) const;


    // Maximum byte size of a serialized row. For schemas with variable-length
    // columns (VARCHAR), this is the upper bound; actual rows may be smaller.
    // For schemas with only fixed-size columns, this is the exact row size.
    uint32_t rowSize() const { return row_size_; }

    // True if this schema contains any variable-length columns (VARCHAR).
    bool hasVariableLengthColumns() const { return has_variable_length_columns_; }

    // Byte offset of column `index` within a serialized row.
    // Precondition: index < columnCount().
    uint32_t offsetOf(std::size_t index) const { return offsets_[index]; }

private:
    std::vector<Column>   columns_;
    std::vector<uint32_t> offsets_; // offsets_[i] corresponds to columns_[i]
    uint32_t              row_size_ = 0;
    bool                  has_variable_length_columns_ = false;
};

} // namespace access_method
