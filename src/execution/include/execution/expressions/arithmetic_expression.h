// src/execution/include/execution/expressions/arithmetic_expression.h
#pragma once

#include "execution/expressions/abstract_expression.h"

namespace execution {

enum class ArithmeticType { ADD, SUB, MUL, DIV };

// Binary arithmetic over numeric operands. This is what makes UPDATE useful:
// without it, a SET clause could only assign literals, and
// `SET balance = balance * 1.1` would be inexpressible.
//
// Result type is the wider of the two operand types: DOUBLE if either side is
// DOUBLE, else INT64 if either side is INT64, else INT32. Integer arithmetic
// wraps rather than promoting on overflow, exactly as the underlying C++ types
// do; there is no overflow detection.
class ArithmeticExpression final : public AbstractExpression {
public:
    // Fails with PlanInvalid if either child is null, and with TypeMismatch at
    // PLAN time if either child's returnType() is not numeric.
    static storage::Result<AbstractExpression::Ref>
        create(ArithmeticType type, AbstractExpression::Ref left,
               AbstractExpression::Ref right);

    // Fails with TypeMismatch if an operand's runtime value is not numeric, and
    // with InvalidRow on integer division by zero. Floating-point division by
    // zero is left alone: it yields IEEE inf/nan, which is well-defined.
    storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const override;

    AbstractExpression::Ref clone() const override {
        return AbstractExpression::Ref(
            new ArithmeticExpression(type_, left_->clone(), right_->clone(), return_type_));
    }

    bool isTrivial() const override { return left_->isTrivial() && right_->isTrivial(); }

    access_method::ColumnType returnType() const override { return return_type_; }

    ArithmeticType arithmeticType() const { return type_; }

private:
    ArithmeticExpression(ArithmeticType type, AbstractExpression::Ref left,
                         AbstractExpression::Ref right, access_method::ColumnType return_type);

    ArithmeticType            type_;
    AbstractExpression::Ref   left_;
    AbstractExpression::Ref   right_;
    access_method::ColumnType return_type_;
};

} // namespace execution
