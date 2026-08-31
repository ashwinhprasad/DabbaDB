// src/execution/src/plan_common.cpp
#include "execution/plan_common.h"

#include <vector>

namespace execution {

using access_method::Column;
using access_method::ColumnType;
using access_method::Schema;
using catalog::SystemCatalog;
using catalog::TableInfo;
using storage::Result;

Result<TableRef> resolveTable(SystemCatalog& catalog, const std::string& table_name) {
    auto info_result = catalog.getTableInfo(table_name);
    if (info_result.isErr()) {
        return Result<TableRef>::err(info_result.error());
    }
    TableInfo info = info_result.take();

    std::vector<Column> columns;
    columns.reserve(info.columns.size());
    for (const auto& column : info.columns) {
        columns.push_back(Column{column.name, column.type, column.length});
    }

    auto schema_result = Schema::create(std::move(columns));
    if (schema_result.isErr()) {
        return Result<TableRef>::err(schema_result.error());
    }

    TableRef table_ref;
    table_ref.table_id   = info.table_id;
    table_ref.table_name = std::move(info.table_name);
    table_ref.file_name  = std::move(info.file_name);
    table_ref.schema     = schema_result.take();
    return Result<TableRef>::ok(std::move(table_ref));
}

bool schemasMatch(const Schema& lhs, const Schema& rhs) {
    if (lhs.columnCount() != rhs.columnCount()) {
        return false;
    }
    for (std::size_t index = 0; index < lhs.columnCount(); ++index) {
        const Column& left  = lhs.columns()[index];
        const Column& right = rhs.columns()[index];
        if (left.name != right.name || left.type != right.type || left.length != right.length) {
            return false;
        }
    }
    return true;
}

Result<Schema> affectedRowsSchema() {
    return Schema::create({Column{AFFECTED_ROWS_COLUMN, ColumnType::INT64, 0}});
}

} // namespace execution
