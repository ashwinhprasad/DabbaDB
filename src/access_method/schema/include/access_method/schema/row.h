// src/access_method/schema/include/access_method/schema/row.h
#pragma once

#include "access_method/schema/schema.h"
#include "storage/common/result.h"

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

namespace access_method {

using Value = std::variant<int32_t, int64_t, double, bool, std::string>;

// One row's worth of typed values, in schema column order.
class Row {
public:
    Row() = default;
    explicit Row(std::vector<Value> values) : values_(std::move(values)) {}

    const std::vector<Value>& values() const { return values_; }
    const Value&               get(std::size_t index) const { return values_[index]; }

    bool operator==(const Row& other) const { return values_ == other.values_; }

    // Packs values_ into dest[0, actual_size) per schema's column layout.
    // Returns the actual number of bytes written (may be less than
    // schema.rowSize() for schemas with variable-length columns).
    // Fails if the value count/types don't match the schema, or a CHAR/VARCHAR
    // value is longer than its column's declared length.
    storage::Result<uint32_t> serialize(const Schema& schema, std::byte* dest) const;

    // Unpacks bytes starting at src into a Row. For variable-length schemas,
    // reads only as many bytes as needed (determined by length prefixes).
    // For fixed-size schemas, reads exactly schema.rowSize() bytes.
    static storage::Result<Row> deserialize(const Schema& schema, const std::byte* src);

private:
    std::vector<Value> values_;
};

} // namespace access_method
