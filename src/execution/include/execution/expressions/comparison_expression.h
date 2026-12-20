// src/execution/include/execution/expressions/comparison_expression.h
#pragma once

#include "execution/expressions/abstract_expression.h"

namespace execution {

enum class ComparisonType { EQ, NE, LT, LE, GT, GE };

// A binary comparison. Always returns BOOLEAN, and delegates every ordering
// decision to compareValues() -- the one place in the engine allowed to decide
// how two Values relate. See value_compare.h for why raw std::variant comparison
// is forbidden.
class ComparisonExpression final : public AbstractExpression {
public:
    // Fails with PlanInvalid if either child is null. Operand types are NOT
    // checked here: an INT32 column against a DOUBLE constant is legal (numeric
    // promotion), and the only pairs that can fail are cross-category ones,
    // which compareValues() rejects per row with TypeMismatch.
    static storage::Result<AbstractExpression::Ref>
        create(ComparisonType type, AbstractExpression::Ref left,
               AbstractExpression::Ref right);

    storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const override;

    AbstractExpression::Ref clone() const override {
        return AbstractExpression::Ref(
            new ComparisonExpression(type_, left_->clone(), right_->clone()));
    }

    bool isTrivial() const override { return left_->isTrivial() && right_->isTrivial(); }

    access_method::ColumnType returnType() const override {
        return access_method::ColumnType::BOOLEAN;
    }

    ComparisonType comparisonType() const { return type_; }

private:
    ComparisonExpression(ComparisonType type, AbstractExpression::Ref left,
                         AbstractExpression::Ref right);

    ComparisonType          type_;
    AbstractExpression::Ref left_;
    AbstractExpression::Ref right_;
};

} // namespace execution
