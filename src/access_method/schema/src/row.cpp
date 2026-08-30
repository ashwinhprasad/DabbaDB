// src/access_method/schema/src/row.cpp
#include "access_method/schema/row.h"

#include <cstring>

namespace access_method {

using storage::Error;
using storage::Result;

namespace {

template <typename T>
Result<void> writeField(const Value& value, const Column& column, std::byte* dest) {
    if (!std::holds_alternative<T>(value)) {
        return Result<void>::err(Error::invalidRow(
            "Column '" + column.name + "' expected a different value type"));
    }
    const T& typed = std::get<T>(value);
    std::memcpy(dest, &typed, sizeof(T));
    return Result<void>::ok();
}

Result<void> writeChar(const Value& value, const Column& column, std::byte* dest) {
    if (!std::holds_alternative<std::string>(value)) {
        return Result<void>::err(Error::invalidRow(
            "Column '" + column.name + "' expected a string value"));
    }
    const std::string& str = std::get<std::string>(value);
    if (str.size() > column.length) {
        return Result<void>::err(Error::recordTooLarge(
            "Value for CHAR column '" + column.name + "' is " + std::to_string(str.size())
            + " bytes, longer than its declared length " + std::to_string(column.length)));
    }
    std::memcpy(dest, str.data(), str.size());
    std::memset(dest + str.size(), 0, column.length - str.size());
    return Result<void>::ok();
}

Value readChar(const Column& column, const std::byte* src) {
    const char* chars = reinterpret_cast<const char*>(src);
    std::size_t len = 0;
    while (len < column.length && chars[len] != '\0') {
        ++len;
    }
    return Value{std::string(chars, len)};
}

} // namespace

Result<void> Row::serialize(const Schema& schema, std::byte* dest) const {
    if (values_.size() != schema.columnCount()) {
        return Result<void>::err(Error::invalidRow(
            "Row has " + std::to_string(values_.size()) + " values but schema has "
            + std::to_string(schema.columnCount()) + " columns"));
    }

    const auto& columns = schema.columns();
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column& column = columns[i];
        std::byte* field_dest = dest + schema.offsetOf(i);

        Result<void> result = Result<void>::ok();
        switch (column.type) {
            case ColumnType::INT32:   result = writeField<int32_t>(values_[i], column, field_dest); break;
            case ColumnType::INT64:   result = writeField<int64_t>(values_[i], column, field_dest); break;
            case ColumnType::DOUBLE:  result = writeField<double>(values_[i], column, field_dest); break;
            case ColumnType::BOOLEAN: result = writeField<bool>(values_[i], column, field_dest); break;
            case ColumnType::CHAR:    result = writeChar(values_[i], column, field_dest); break;
        }
        if (result.isErr()) {
            return result;
        }
    }
    return Result<void>::ok();
}

Result<Row> Row::deserialize(const Schema& schema, const std::byte* src) {
    const auto& columns = schema.columns();
    std::vector<Value> values;
    values.reserve(columns.size());

    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column&    column = columns[i];
        const std::byte* field_src = src + schema.offsetOf(i);

        switch (column.type) {
            case ColumnType::INT32: {
                int32_t v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                break;
            }
            case ColumnType::INT64: {
                int64_t v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                break;
            }
            case ColumnType::DOUBLE: {
                double v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                break;
            }
            case ColumnType::BOOLEAN: {
                bool v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                break;
            }
            case ColumnType::CHAR:
                values.push_back(readChar(column, field_src));
                break;
        }
    }
    return Result<Row>::ok(Row(std::move(values)));
}

} // namespace access_method
