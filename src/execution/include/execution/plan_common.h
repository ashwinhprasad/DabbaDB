// src/execution/include/execution/plan_common.h
#pragma once

#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "storage/common/result.h"
#include "storage/page_directory/page_directory.h"

#include <string>

namespace execution {

// Everything a plan node needs in order to reach a table at run time, resolved
// ONCE when the plan is built.
//
// This matters: every catalog::SystemCatalog lookup is a full sequential scan of
// dabbadb_tables plus dabbadb_columns. Resolving per row, or even per executor init(),
// would make a trivial query quadratic in the number of registered tables.
struct TableRef {
    storage::LogicalPageId table_id = storage::INVALID_LOGICAL_PAGE_ID;
    std::string            table_name;
    std::string            file_name;
    access_method::Schema  schema; // rebuilt from the catalog's ColumnInfo list
};

// Looks up `table_name` and rebuilds its Schema from the catalog's column rows.
// Fails with TableNotFound if it is not registered, or SchemaInvalid if the
// catalog's stored columns no longer form a valid schema.
storage::Result<TableRef> resolveTable(catalog::SystemCatalog& catalog,
                                        const std::string&      table_name);

// True if two schemas have identical column count, names, types and lengths.
// Used for plan-time shape checks (an Insert or Update child against its target
// table) and for SeqScanExecutor's catalog-versus-header cross-check.
bool schemasMatch(const access_method::Schema& lhs, const access_method::Schema& rhs);

// Every DML plan node outputs exactly one row with exactly this one column.
inline constexpr const char* AFFECTED_ROWS_COLUMN = "affected_rows";

// The single-INT64-column schema shared by Insert/Update/Delete plan nodes.
storage::Result<access_method::Schema> affectedRowsSchema();

} // namespace execution
