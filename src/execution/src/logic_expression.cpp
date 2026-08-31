// src/execution/src/logic_expression.cpp
#include "execution/expressions/logic_expression.h"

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

// Evaluates `expression` and insists the result really is a bool. returnType()
// was checked when the plan was built, but a ColumnValueExpression only knows
// its *declared* type, so the runtime check still earns its keep.
Result<bool> evaluateAsBool(const AbstractExpression& expression, const Row& row,
                            const Schema& schema) {
    auto result = expression.evaluate(row, schema);
    if (result.isErr()) {
        return Result<bool>::err(result.error());
    }
    if (!std::holds_alternative<bool>(result.value())) {
        return Result<bool>::err(Error::typeMismatch(
            "A boolean operand is required, but the operand evaluated to "
            + typeNameOf(result.value())));
    }
    return Result<bool>::ok(std::get<bool>(result.value()));
}

} // namespace

LogicExpression::LogicExpression(LogicType type, AbstractExpression::Ref left,
                                 AbstractExpression::Ref right)
    : type_(type), left_(std::move(left)), right_(std::move(right)) {}

Result<AbstractExpression::Ref> LogicExpression::create(LogicType               type,
                                                        AbstractExpression::Ref left,
                                                        AbstractExpression::Ref right) {
    if (left == nullptr) {
        return Result<AbstractExpression::Ref>::err(
            Error::planInvalid("A logic expression needs a left operand"));
    }
    if (type == LogicType::NOT) {
        if (right != nullptr) {
            return Result<AbstractExpression::Ref>::err(
                Error::planInvalid("NOT takes exactly one operand"));
        }
    } else if (right == nullptr) {
        return Result<AbstractExpression::Ref>::err(
            Error::planInvalid("AND/OR take exactly two operands"));
    }

    if (left->returnType() != ColumnType::BOOLEAN) {
        return Result<AbstractExpression::Ref>::err(Error::typeMismatch(
            "A logic expression's left operand must be BOOLEAN, not "
            + typeNameOf(left->returnType())));
    }
    if (right != nullptr && right->returnType() != ColumnType::BOOLEAN) {
        return Result<AbstractExpression::Ref>::err(Error::typeMismatch(
            "A logic expression's right operand must be BOOLEAN, not "
            + typeNameOf(right->returnType())));
    }

    return Result<AbstractExpression::Ref>::ok(
        AbstractExpression::Ref(new LogicExpression(type, std::move(left), std::move(right))));
}

Result<Value> LogicExpression::evaluate(const Row& row, const Schema& schema) const {
    auto left_result = evaluateAsBool(*left_, row, schema);
    if (left_result.isErr()) {
        return Result<Value>::err(left_result.error());
    }
    const bool left = left_result.value();

    switch (type_) {
        case LogicType::NOT:
            return Result<Value>::ok(Value{!left});

        case LogicType::AND:
            if (!left) { return Result<Value>::ok(Value{false}); } // short-circuit
            break;

        case LogicType::OR:
            if (left) { return Result<Value>::ok(Value{true}); }   // short-circuit
            break;
    }

    auto right_result = evaluateAsBool(*right_, row, schema);
    if (right_result.isErr()) {
        return Result<Value>::err(right_result.error());
    }
    return Result<Value>::ok(Value{right_result.value()});
}

} // namespace execution
