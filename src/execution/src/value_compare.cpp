// src/execution/src/value_compare.cpp
#include "execution/value_compare.h"

#include <variant>

namespace execution {

using access_method::ColumnType;
using access_method::Value;
using storage::Error;
using storage::Result;

namespace {

bool isIntegral(const Value& value) {
    return std::holds_alternative<int32_t>(value) || std::holds_alternative<int64_t>(value);
}

int64_t asInt64(const Value& value) {
    if (std::holds_alternative<int32_t>(value)) {
        return static_cast<int64_t>(std::get<int32_t>(value));
    }
    return std::get<int64_t>(value);
}

double asDouble(const Value& value) {
    if (std::holds_alternative<int32_t>(value)) {
        return static_cast<double>(std::get<int32_t>(value));
    }
    if (std::holds_alternative<int64_t>(value)) {
        return static_cast<double>(std::get<int64_t>(value));
    }
    return std::get<double>(value);
}

template <typename T>
int threeWay(T lhs, T rhs) {
    if (lhs < rhs) { return -1; }
    if (rhs < lhs) { return 1; }
    return 0;
}

} // namespace

ValueCategory categoryOf(const Value& value) {
    if (std::holds_alternative<bool>(value))        { return ValueCategory::Boolean; }
    if (std::holds_alternative<std::string>(value)) { return ValueCategory::String; }
    return ValueCategory::Numeric;
}

ValueCategory categoryOf(ColumnType type) {
    switch (type) {
        case ColumnType::BOOLEAN: return ValueCategory::Boolean;
        case ColumnType::CHAR:
        case ColumnType::VARCHAR: return ValueCategory::String;
        case ColumnType::INT32:
        case ColumnType::INT64:
        case ColumnType::DOUBLE:  break;
    }
    return ValueCategory::Numeric;
}

std::string typeNameOf(const Value& value) {
    if (std::holds_alternative<int32_t>(value))     { return "INT32"; }
    if (std::holds_alternative<int64_t>(value))     { return "INT64"; }
    if (std::holds_alternative<double>(value))      { return "DOUBLE"; }
    if (std::holds_alternative<bool>(value))        { return "BOOLEAN"; }
    return "STRING";
}

std::string typeNameOf(ColumnType type) {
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

Result<int> compareValues(const Value& lhs, const Value& rhs) {
    const ValueCategory lhs_category = categoryOf(lhs);
    if (lhs_category != categoryOf(rhs)) {
        return Result<int>::err(Error::typeMismatch(
            "Cannot compare " + typeNameOf(lhs) + " with " + typeNameOf(rhs)));
    }

    switch (lhs_category) {
        case ValueCategory::Boolean:
            return Result<int>::ok(threeWay(std::get<bool>(lhs), std::get<bool>(rhs)));

        case ValueCategory::String: {
            const int raw = std::get<std::string>(lhs).compare(std::get<std::string>(rhs));
            return Result<int>::ok(raw < 0 ? -1 : (raw > 0 ? 1 : 0));
        }

        case ValueCategory::Numeric:
            // Exact integer comparison whenever both sides are integral; only
            // fall back to double (and its 2^53 precision limit) if one side
            // genuinely is a double.
            if (isIntegral(lhs) && isIntegral(rhs)) {
                return Result<int>::ok(threeWay(asInt64(lhs), asInt64(rhs)));
            }
            return Result<int>::ok(threeWay(asDouble(lhs), asDouble(rhs)));
    }

    return Result<int>::err(Error::typeMismatch("Unhandled value category"));
}

Result<Value> coerceTo(const Value& value, ColumnType target) {
    if (categoryOf(value) != categoryOf(target)) {
        return Result<Value>::err(Error::typeMismatch(
            "Cannot store a " + typeNameOf(value) + " value in a " + typeNameOf(target)
            + " column"));
    }

    switch (target) {
        case ColumnType::INT32:
            return Result<Value>::ok(Value{static_cast<int32_t>(
                isIntegral(value) ? asInt64(value) : static_cast<int64_t>(asDouble(value)))});
        case ColumnType::INT64:
            return Result<Value>::ok(Value{
                isIntegral(value) ? asInt64(value) : static_cast<int64_t>(asDouble(value))});
        case ColumnType::DOUBLE:
            return Result<Value>::ok(Value{asDouble(value)});
        case ColumnType::BOOLEAN:
        case ColumnType::CHAR:
        case ColumnType::VARCHAR:
            // Already the right alternative; the category check above guaranteed it.
            return Result<Value>::ok(value);
    }

    return Result<Value>::err(Error::typeMismatch("Unhandled column type"));
}

} // namespace execution
