// src/execution/include/execution/expressions/column_value_expression.h
#pragma once

#include "execution/expressions/abstract_expression.h"

#include <cstddef>
#include <string>

namespace execution {

// A reference to one column of the input row, resolved to an ordinal index when
// the plan is built so that evaluation is a single vector index, never a name
// lookup. Executors and expressions below this point never see column names.
class ColumnValueExpression final : public AbstractExpression {
public:
    // Resolves `column_name` against `schema`. Fails with ColumnNotFound if the
    // schema has no such column.
    static storage::Result<AbstractExpression::Ref>
        create(const access_method::Schema& schema, const std::string& column_name);

    // Index-based overload, for a planner that already knows the ordinal.
    // Fails with ColumnNotFound if column_index >= schema.columnCount().
    static storage::Result<AbstractExpression::Ref>
        create(const access_method::Schema& schema, std::size_t column_index);

    storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const override;

    AbstractExpression::Ref clone() const override {
        return AbstractExpression::Ref(new ColumnValueExpression(column_index_, column_));
    }

    bool isTrivial() const override { return true; }
    access_method::ColumnType returnType()   const override { return column_.type; }
    uint32_t                  returnLength() const override { return column_.length; }

    std::size_t        columnIndex() const { return column_index_; }
    const std::string& columnName()  const { return column_.name; }

private:
    ColumnValueExpression(std::size_t column_index, access_method::Column column);

    std::size_t           column_index_;
    access_method::Column column_; // name/type/length copied out of the source schema
};

} // namespace execution
