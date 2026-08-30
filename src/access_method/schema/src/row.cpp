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

// Writes a VARCHAR value: 2-byte length prefix followed by the string data.
// Returns the actual number of bytes written (2 + string length).
Result<uint32_t> writeVarChar(const Value& value, const Column& column, std::byte* dest) {
    if (!std::holds_alternative<std::string>(value)) {
        return Result<uint32_t>::err(Error::invalidRow(
            "Column '" + column.name + "' expected a string value"));
    }
    const std::string& str = std::get<std::string>(value);
    if (str.size() > column.length) {
        return Result<uint32_t>::err(Error::recordTooLarge(
            "Value for VARCHAR column '" + column.name + "' is " + std::to_string(str.size())
            + " bytes, longer than its declared max length " + std::to_string(column.length)));
    }
    const uint16_t length = static_cast<uint16_t>(str.size());
    std::memcpy(dest, &length, sizeof(uint16_t));
    std::memcpy(dest + sizeof(uint16_t), str.data(), str.size());
    return Result<uint32_t>::ok(sizeof(uint16_t) + static_cast<uint32_t>(str.size()));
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

Result<uint32_t> Row::serialize(const Schema& schema, std::byte* dest) const {
    if (values_.size() != schema.columnCount()) {
        return Result<uint32_t>::err(Error::invalidRow(
            "Row has " + std::to_string(values_.size()) + " values but schema has "
            + std::to_string(schema.columnCount()) + " columns"));
    }

    const auto& columns = schema.columns();
    uint32_t current_offset = 0;

    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column& column = columns[i];
        std::byte* field_dest = dest + current_offset;

        switch (column.type) {
            case ColumnType::INT32: {
                auto result = writeField<int32_t>(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += sizeof(int32_t);
                break;
            }
            case ColumnType::INT64: {
                auto result = writeField<int64_t>(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += sizeof(int64_t);
                break;
            }
            case ColumnType::DOUBLE: {
                auto result = writeField<double>(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += sizeof(double);
                break;
            }
            case ColumnType::BOOLEAN: {
                auto result = writeField<bool>(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += sizeof(bool);
                break;
            }
            case ColumnType::CHAR: {
                auto result = writeChar(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += column.length;
                break;
            }
            case ColumnType::VARCHAR: {
                auto result = writeVarChar(values_[i], column, field_dest);
                if (result.isErr()) return Result<uint32_t>::err(result.error());
                current_offset += result.take();
                break;
            }
        }
    }
    return Result<uint32_t>::ok(current_offset);
}

Result<Row> Row::deserialize(const Schema& schema, const std::byte* src) {
    const auto& columns = schema.columns();
    std::vector<Value> values;
    values.reserve(columns.size());

    uint32_t current_offset = 0;

    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column&    column = columns[i];
        const std::byte* field_src = src + current_offset;

        switch (column.type) {
            case ColumnType::INT32: {
                int32_t v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                current_offset += sizeof(int32_t);
                break;
            }
            case ColumnType::INT64: {
                int64_t v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                current_offset += sizeof(int64_t);
                break;
            }
            case ColumnType::DOUBLE: {
                double v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                current_offset += sizeof(double);
                break;
            }
            case ColumnType::BOOLEAN: {
                bool v;
                std::memcpy(&v, field_src, sizeof(v));
                values.emplace_back(v);
                current_offset += sizeof(bool);
                break;
            }
            case ColumnType::CHAR:
                values.push_back(readChar(column, field_src));
                current_offset += column.length;
                break;
            case ColumnType::VARCHAR: {
                uint16_t length;
                std::memcpy(&length, field_src, sizeof(uint16_t));
                const char* str_data = reinterpret_cast<const char*>(field_src + sizeof(uint16_t));
                values.emplace_back(std::string(str_data, length));
                current_offset += sizeof(uint16_t) + length;
                break;
            }
        }
    }
    return Result<Row>::ok(Row(std::move(values)));
}

} // namespace access_method
