// src/execution/include/execution/expressions/logic_expression.h
#pragma once

#include "execution/expressions/abstract_expression.h"

namespace execution {

enum class LogicType { AND, OR, NOT };

// Boolean connectives over BOOLEAN-typed children. There are no NULLs in this
// engine, so this is ordinary two-valued logic: no SQL UNKNOWN, no three-valued
// truth table.
class LogicExpression final : public AbstractExpression {
public:
    // AND/OR take two children; NOT takes one (pass nullptr as `right`).
    //
    // Fails with PlanInvalid on the wrong child count, and with TypeMismatch at
    // PLAN time if a child's returnType() is not BOOLEAN -- a static check that a
    // runtime-only check would defer to the first row.
    static storage::Result<AbstractExpression::Ref>
        create(LogicType type, AbstractExpression::Ref left, AbstractExpression::Ref right);

    // IMPORTANT: AND stops at the first false operand and OR at the first true
    // one, so an error in the skipped branch is not reported. `false AND (id >
    // 'text')` therefore succeeds rather than failing with TypeMismatch. That is
    // deliberate and matches every real SQL engine -- it is not a bug.
    storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const override;

    AbstractExpression::Ref clone() const override {
        return AbstractExpression::Ref(
            new LogicExpression(type_, left_->clone(), right_ ? right_->clone() : nullptr));
    }

    bool isTrivial() const override { return left_->isTrivial() && (!right_ || right_->isTrivial()); }

    access_method::ColumnType returnType() const override {
        return access_method::ColumnType::BOOLEAN;
    }

    LogicType logicType() const { return type_; }

private:
    LogicExpression(LogicType type, AbstractExpression::Ref left, AbstractExpression::Ref right);

    LogicType               type_;
    AbstractExpression::Ref left_;
    AbstractExpression::Ref right_; // null for NOT
};

} // namespace execution
