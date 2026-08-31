// src/execution/src/comparison_expression.cpp
#include "execution/expressions/comparison_expression.h"

#include "execution/value_compare.h"

namespace execution {

using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Error;
using storage::Result;

ComparisonExpression::ComparisonExpression(ComparisonType type, AbstractExpression::Ref left,
                                           AbstractExpression::Ref right)
    : type_(type), left_(std::move(left)), right_(std::move(right)) {}

Result<AbstractExpression::Ref> ComparisonExpression::create(ComparisonType          type,
                                                             AbstractExpression::Ref left,
                                                             AbstractExpression::Ref right) {
    if (left == nullptr || right == nullptr) {
        return Result<AbstractExpression::Ref>::err(
            Error::planInvalid("A comparison needs two non-null operands"));
    }
    return Result<AbstractExpression::Ref>::ok(AbstractExpression::Ref(
        new ComparisonExpression(type, std::move(left), std::move(right))));
}

Result<Value> ComparisonExpression::evaluate(const Row& row, const Schema& schema) const {
    auto left_result = left_->evaluate(row, schema);
    if (left_result.isErr()) {
        return Result<Value>::err(left_result.error());
    }
    auto right_result = right_->evaluate(row, schema);
    if (right_result.isErr()) {
        return Result<Value>::err(right_result.error());
    }

    auto ordering_result = compareValues(left_result.value(), right_result.value());
    if (ordering_result.isErr()) {
        return Result<Value>::err(ordering_result.error());
    }
    const int ordering = ordering_result.value();

    switch (type_) {
        case ComparisonType::EQ: return Result<Value>::ok(Value{ordering == 0});
        case ComparisonType::NE: return Result<Value>::ok(Value{ordering != 0});
        case ComparisonType::LT: return Result<Value>::ok(Value{ordering <  0});
        case ComparisonType::LE: return Result<Value>::ok(Value{ordering <= 0});
        case ComparisonType::GT: return Result<Value>::ok(Value{ordering >  0});
        case ComparisonType::GE: return Result<Value>::ok(Value{ordering >= 0});
    }

    return Result<Value>::err(Error::planInvalid("Unhandled comparison operator"));
}

} // namespace execution
