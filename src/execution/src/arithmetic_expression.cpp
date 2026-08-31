// src/execution/src/arithmetic_expression.cpp
#include "execution/expressions/arithmetic_expression.h"

#include "execution/value_compare.h"

#include <variant>

namespace execution {

using access_method::ColumnType;
using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Error;
using storage::Result;

namespace {

// The wider of two numeric column types.
ColumnType widerOf(ColumnType lhs, ColumnType rhs) {
    if (lhs == ColumnType::DOUBLE || rhs == ColumnType::DOUBLE) { return ColumnType::DOUBLE; }
    if (lhs == ColumnType::INT64  || rhs == ColumnType::INT64)  { return ColumnType::INT64; }
    return ColumnType::INT32;
}

bool isIntegral(const Value& value) {
    return std::holds_alternative<int32_t>(value) || std::holds_alternative<int64_t>(value);
}

int64_t asInt64(const Value& value) {
    return std::holds_alternative<int32_t>(value) ? static_cast<int64_t>(std::get<int32_t>(value))
                                                  : std::get<int64_t>(value);
}

double asDouble(const Value& value) {
    if (std::holds_alternative<double>(value)) { return std::get<double>(value); }
    return static_cast<double>(asInt64(value));
}

// Narrows an int64 result back to the statically-computed return type, so that
// INT32 + INT32 stays an INT32 and can be written straight into an INT32 column.
Value narrowTo(ColumnType type, int64_t value) {
    return type == ColumnType::INT32 ? Value{static_cast<int32_t>(value)} : Value{value};
}

} // namespace

ArithmeticExpression::ArithmeticExpression(ArithmeticType type, AbstractExpression::Ref left,
                                           AbstractExpression::Ref right, ColumnType return_type)
    : type_(type), left_(std::move(left)), right_(std::move(right)), return_type_(return_type) {}

Result<AbstractExpression::Ref> ArithmeticExpression::create(ArithmeticType          type,
                                                             AbstractExpression::Ref left,
                                                             AbstractExpression::Ref right) {
    if (left == nullptr || right == nullptr) {
        return Result<AbstractExpression::Ref>::err(
            Error::planInvalid("An arithmetic expression needs two non-null operands"));
    }
    if (categoryOf(left->returnType()) != ValueCategory::Numeric
        || categoryOf(right->returnType()) != ValueCategory::Numeric) {
        return Result<AbstractExpression::Ref>::err(Error::typeMismatch(
            "Arithmetic needs numeric operands, but got " + typeNameOf(left->returnType())
            + " and " + typeNameOf(right->returnType())));
    }

    const ColumnType return_type = widerOf(left->returnType(), right->returnType());
    return Result<AbstractExpression::Ref>::ok(AbstractExpression::Ref(
        new ArithmeticExpression(type, std::move(left), std::move(right), return_type)));
}

Result<Value> ArithmeticExpression::evaluate(const Row& row, const Schema& schema) const {
    auto left_result = left_->evaluate(row, schema);
    if (left_result.isErr()) {
        return Result<Value>::err(left_result.error());
    }
    auto right_result = right_->evaluate(row, schema);
    if (right_result.isErr()) {
        return Result<Value>::err(right_result.error());
    }
    const Value& left  = left_result.value();
    const Value& right = right_result.value();

    if (categoryOf(left) != ValueCategory::Numeric
        || categoryOf(right) != ValueCategory::Numeric) {
        return Result<Value>::err(Error::typeMismatch(
            "Arithmetic needs numeric operands, but got " + typeNameOf(left) + " and "
            + typeNameOf(right)));
    }

    if (return_type_ != ColumnType::DOUBLE && isIntegral(left) && isIntegral(right)) {
        const int64_t lhs = asInt64(left);
        const int64_t rhs = asInt64(right);
        switch (type_) {
            case ArithmeticType::ADD: return Result<Value>::ok(narrowTo(return_type_, lhs + rhs));
            case ArithmeticType::SUB: return Result<Value>::ok(narrowTo(return_type_, lhs - rhs));
            case ArithmeticType::MUL: return Result<Value>::ok(narrowTo(return_type_, lhs * rhs));
            case ArithmeticType::DIV:
                if (rhs == 0) {
                    return Result<Value>::err(Error::invalidRow("Integer division by zero"));
                }
                return Result<Value>::ok(narrowTo(return_type_, lhs / rhs));
        }
    }

    const double lhs = asDouble(left);
    const double rhs = asDouble(right);
    switch (type_) {
        case ArithmeticType::ADD: return Result<Value>::ok(Value{lhs + rhs});
        case ArithmeticType::SUB: return Result<Value>::ok(Value{lhs - rhs});
        case ArithmeticType::MUL: return Result<Value>::ok(Value{lhs * rhs});
        case ArithmeticType::DIV: return Result<Value>::ok(Value{lhs / rhs});
    }

    return Result<Value>::err(Error::planInvalid("Unhandled arithmetic operator"));
}

} // namespace execution
