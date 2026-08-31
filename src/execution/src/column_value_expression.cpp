// src/execution/src/column_value_expression.cpp
#include "execution/expressions/column_value_expression.h"

#include "execution/value_compare.h"

namespace execution {

using access_method::Column;
using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Error;
using storage::Result;

ColumnValueExpression::ColumnValueExpression(std::size_t column_index, Column column)
    : column_index_(column_index), column_(std::move(column)) {}

Result<AbstractExpression::Ref> ColumnValueExpression::create(const Schema&      schema,
                                                              const std::string& column_name) {
    auto index = schema.indexOf(column_name);
    if (!index.has_value()) {
        return Result<AbstractExpression::Ref>::err(
            Error::columnNotFound("No column named '" + column_name + "' in this schema"));
    }
    return create(schema, *index);
}

Result<AbstractExpression::Ref> ColumnValueExpression::create(const Schema& schema,
                                                              std::size_t   column_index) {
    if (column_index >= schema.columnCount()) {
        return Result<AbstractExpression::Ref>::err(Error::columnNotFound(
            "Column index " + std::to_string(column_index) + " is out of range for a schema with "
            + std::to_string(schema.columnCount()) + " columns"));
    }
    return Result<AbstractExpression::Ref>::ok(AbstractExpression::Ref(
        new ColumnValueExpression(column_index, schema.columns()[column_index])));
}

Result<Value> ColumnValueExpression::evaluate(const Row& row, const Schema& schema) const {
    // Guards against an expression wired to the wrong child: the index was
    // validated against the schema it was built from, not against this row.
    if (row.values().size() != schema.columnCount()) {
        return Result<Value>::err(Error::invalidRow(
            "Row has " + std::to_string(row.values().size()) + " values but its schema declares "
            + std::to_string(schema.columnCount()) + " columns"));
    }
    if (column_index_ >= row.values().size()) {
        return Result<Value>::err(Error::columnNotFound(
            "Column index " + std::to_string(column_index_) + " is out of range for a row with "
            + std::to_string(row.values().size()) + " values"));
    }

    const Value& value = row.get(column_index_);
    if (categoryOf(value) != categoryOf(column_.type)) {
        return Result<Value>::err(Error::typeMismatch(
            "Column '" + column_.name + "' is declared " + typeNameOf(column_.type)
            + " but the row holds a " + typeNameOf(value) + " value"));
    }
    return Result<Value>::ok(value);
}

} // namespace execution
