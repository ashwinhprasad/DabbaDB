// src/execution/src/constant_expression.cpp
#include "execution/expressions/constant_expression.h"

#include <string>
#include <variant>

namespace execution {

using access_method::ColumnType;
using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Result;

namespace {

ColumnType typeOfConstant(const Value& value) {
    if (std::holds_alternative<int32_t>(value)) { return ColumnType::INT32; }
    if (std::holds_alternative<int64_t>(value)) { return ColumnType::INT64; }
    if (std::holds_alternative<double>(value))  { return ColumnType::DOUBLE; }
    if (std::holds_alternative<bool>(value))    { return ColumnType::BOOLEAN; }
    return ColumnType::VARCHAR;
}

// A VARCHAR column must declare a nonzero length (Schema::create rejects 0), so
// an empty string literal still reports a width of 1. It only matters when a
// constant is projected into an output schema.
uint32_t lengthOfConstant(const Value& value) {
    if (!std::holds_alternative<std::string>(value)) {
        return 0;
    }
    const std::size_t size = std::get<std::string>(value).size();
    return size == 0 ? 1 : static_cast<uint32_t>(size);
}

} // namespace

ConstantExpression::ConstantExpression(Value value, ColumnType type, uint32_t length)
    : value_(std::move(value)), type_(type), length_(length) {}

AbstractExpression::Ref ConstantExpression::create(Value value) {
    const ColumnType type   = typeOfConstant(value);
    const uint32_t   length = lengthOfConstant(value);
    return AbstractExpression::Ref(new ConstantExpression(std::move(value), type, length));
}

Result<Value> ConstantExpression::evaluate(const Row& /*row*/, const Schema& /*schema*/) const {
    return Result<Value>::ok(value_);
}

} // namespace execution
