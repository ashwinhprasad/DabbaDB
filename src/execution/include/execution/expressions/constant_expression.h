// src/execution/include/execution/expressions/constant_expression.h
#pragma once

#include "execution/expressions/abstract_expression.h"

namespace execution {

// A literal. Its type is derived from which Value alternative it holds; string
// literals type as VARCHAR, which compares and assigns identically to CHAR
// (value_compare.h puts both in ValueCategory::String).
//
// IMPORTANT: Value{"text"} yields a std::string only because this project builds
// as C++20. Before P0608R3 the variant's converting constructor preferred the
// bool alternative for a const char*. Do not lower the standard.
class ConstantExpression final : public AbstractExpression {
public:
    // Infallible: every Value is a valid constant.
    static AbstractExpression::Ref create(access_method::Value value);

    storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const override;

    AbstractExpression::Ref clone() const override {
        return AbstractExpression::Ref(new ConstantExpression(value_, type_, length_));
    }

    bool isTrivial() const override { return true; }
    access_method::ColumnType returnType()   const override { return type_; }
    uint32_t                  returnLength() const override { return length_; }

    const access_method::Value& value() const { return value_; }

private:
    ConstantExpression(access_method::Value value, access_method::ColumnType type,
                       uint32_t length);

    access_method::Value      value_;
    access_method::ColumnType type_;
    uint32_t                  length_; // the literal's own size, for string constants
};

} // namespace execution
