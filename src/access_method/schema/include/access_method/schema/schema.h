// src/access_method/schema/include/access_method/schema/schema.h
#pragma once

#include "access_method/schema/column.h"
#include "storage/common/result.h"

#include <cstdint>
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
    uint32_t                   rowSize() const { return row_size_; }

    // Byte offset of column `index` within a serialized row.
    // Precondition: index < columnCount().
    uint32_t offsetOf(std::size_t index) const { return offsets_[index]; }

private:
    std::vector<Column>   columns_;
    std::vector<uint32_t> offsets_; // offsets_[i] corresponds to columns_[i]
    uint32_t               row_size_ = 0;
};

} // namespace access_method
