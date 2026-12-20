// src/catalog/src/system_catalog.cpp
#include "catalog/system_catalog.h"

#include <algorithm>
#include <utility>

namespace catalog {

using access_method::Column;
using access_method::ColumnType;
using access_method::Row;
using access_method::Schema;
using access_method::TableHeap;
using access_method::Value;
using storage::BufferPoolManager;
using storage::Error;
using storage::LogicalPageId;
using storage::PageDirectory;
using storage::Result;

namespace {

// dabbadb_tables and dabbadb_columns are the first two tables ever created in a fresh
// database (see bootstrap()), so their header pages land on these fixed
// logical ids. This is the catalog's own bootstrap anchor, in lieu of a
// catalog-of-catalogs.
inline constexpr LogicalPageId DABBADB_TABLES_HEADER_PAGE_ID  = 0;
inline constexpr LogicalPageId DABBADB_COLUMNS_HEADER_PAGE_ID = 2;

// Not tied to MAX_COLUMN_NAME_LENGTH (that limit is about fitting a column
// name into a table header page's fixed-width slot); these are ordinary row
// values with no such constraint, just a generous identifier cap.
inline constexpr uint32_t CATALOG_NAME_MAX_LENGTH = 63;

// ─── dabbadb_tables: table_id | table_name | file_name ────────────────────────────
inline constexpr std::size_t PGT_TABLE_ID   = 0;
inline constexpr std::size_t PGT_TABLE_NAME = 1;
inline constexpr std::size_t PGT_FILE_NAME  = 2;

// ─── dabbadb_columns: table_id | column_name | column_type | column_length | ordinal_position ──
inline constexpr std::size_t PGC_TABLE_ID         = 0;
inline constexpr std::size_t PGC_COLUMN_NAME      = 1;
inline constexpr std::size_t PGC_COLUMN_TYPE      = 2;
inline constexpr std::size_t PGC_COLUMN_LENGTH    = 3;
inline constexpr std::size_t PGC_ORDINAL_POSITION = 4;

Result<Schema> pgTablesSchema() {
    return Schema::create({
        Column{"table_id", ColumnType::INT64, 0},
        Column{"table_name", ColumnType::VARCHAR, CATALOG_NAME_MAX_LENGTH},
        Column{"file_name", ColumnType::VARCHAR, CATALOG_NAME_MAX_LENGTH},
    });
}

Result<Schema> pgColumnsSchema() {
    return Schema::create({
        Column{"table_id", ColumnType::INT64, 0},
        Column{"column_name", ColumnType::VARCHAR, CATALOG_NAME_MAX_LENGTH},
        Column{"column_type", ColumnType::INT32, 0},
        Column{"column_length", ColumnType::INT32, 0},
        Column{"ordinal_position", ColumnType::INT32, 0},
    });
}

// A TableInfo for one of the catalog's own tables, from its Schema.
TableInfo describeSystemTable(const char* name, LogicalPageId id, const Schema& schema) {
    TableInfo info;
    info.table_id   = id;
    info.table_name = name;
    info.file_name  = SYSTEM_CATALOG_FILE_NAME;
    for (const Column& column : schema.columns()) {
        info.columns.push_back(ColumnInfo{column.name, column.type, column.length});
    }
    return info;
}

} // namespace

std::vector<TableInfo> SystemCatalog::systemTables() {
    std::vector<TableInfo> tables;
    // The schemas are compile-time constants that Schema::create accepts (bootstrap()
    // depends on that), so a failure here is not a runtime condition.
    if (auto schema = pgTablesSchema(); schema.isOk()) {
        tables.push_back(describeSystemTable("dabbadb_tables", DABBADB_TABLES_HEADER_PAGE_ID, schema.value()));
    }
    if (auto schema = pgColumnsSchema(); schema.isOk()) {
        tables.push_back(describeSystemTable("dabbadb_columns", DABBADB_COLUMNS_HEADER_PAGE_ID, schema.value()));
    }
    return tables;
}

SystemCatalog::SystemCatalog(TableHeap dabbadb_tables, TableHeap dabbadb_columns)
    : dabbadb_tables_(std::move(dabbadb_tables)), dabbadb_columns_(std::move(dabbadb_columns)) {}

Result<SystemCatalog> SystemCatalog::bootstrap(BufferPoolManager&    bpm,
                                                const PageDirectory& page_directory) {
    if (page_directory.pageCount() != 0) {
        return Result<SystemCatalog>::err(Error::catalogCorrupted(
            "SystemCatalog::bootstrap requires a brand-new database (pageCount() must be 0)"));
    }

    auto tables_schema_result = pgTablesSchema();
    if (tables_schema_result.isErr()) {
        return Result<SystemCatalog>::err(tables_schema_result.error());
    }
    auto tables_result =
        TableHeap::create(bpm, tables_schema_result.take(), SYSTEM_CATALOG_FILE_NAME);
    if (tables_result.isErr()) {
        return Result<SystemCatalog>::err(tables_result.error());
    }
    TableHeap dabbadb_tables = tables_result.take();
    if (dabbadb_tables.tableId() != DABBADB_TABLES_HEADER_PAGE_ID) {
        return Result<SystemCatalog>::err(
            Error::catalogCorrupted("dabbadb_tables did not land on its reserved header page id"));
    }

    auto columns_schema_result = pgColumnsSchema();
    if (columns_schema_result.isErr()) {
        return Result<SystemCatalog>::err(columns_schema_result.error());
    }
    auto columns_result =
        TableHeap::create(bpm, columns_schema_result.take(), SYSTEM_CATALOG_FILE_NAME);
    if (columns_result.isErr()) {
        return Result<SystemCatalog>::err(columns_result.error());
    }
    TableHeap dabbadb_columns = columns_result.take();
    if (dabbadb_columns.tableId() != DABBADB_COLUMNS_HEADER_PAGE_ID) {
        return Result<SystemCatalog>::err(
            Error::catalogCorrupted("dabbadb_columns did not land on its reserved header page id"));
    }

    return Result<SystemCatalog>::ok(SystemCatalog(std::move(dabbadb_tables), std::move(dabbadb_columns)));
}

Result<SystemCatalog> SystemCatalog::open(BufferPoolManager& bpm) {
    auto tables_result =
        TableHeap::open(bpm, DABBADB_TABLES_HEADER_PAGE_ID, SYSTEM_CATALOG_FILE_NAME);
    if (tables_result.isErr()) {
        return Result<SystemCatalog>::err(tables_result.error());
    }
    auto columns_result =
        TableHeap::open(bpm, DABBADB_COLUMNS_HEADER_PAGE_ID, SYSTEM_CATALOG_FILE_NAME);
    if (columns_result.isErr()) {
        return Result<SystemCatalog>::err(columns_result.error());
    }
    return Result<SystemCatalog>::ok(SystemCatalog(tables_result.take(), columns_result.take()));
}

Result<void> SystemCatalog::registerTable(const std::string& table_name,
                                           const std::string& file_name,
                                           LogicalPageId       table_id,
                                           const Schema&        schema, transaction::Transaction* txn) {
    if (txn) {
        auto locked = txn->lock(transaction::Resource::catalog(), transaction::LockMode::X);
        if (locked.isErr()) return locked;
    }
    for (auto it = dabbadb_tables_.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        if (row_result.isErr()) {
            return Result<void>::err(row_result.error());
        }
        if (std::get<std::string>(row_result.value().get(PGT_TABLE_NAME)) == table_name) {
            return Result<void>::err(
                Error::duplicateTable("Table '" + table_name + "' is already registered"));
        }
    }

    Row table_row(std::vector<Value>{static_cast<int64_t>(table_id), table_name, file_name});
    auto insert_table_result = dabbadb_tables_.insertRow(table_row, txn);
    if (insert_table_result.isErr()) {
        return Result<void>::err(insert_table_result.error());
    }

    const auto& columns = schema.columns();
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column& column = columns[i];
        Row           column_row(std::vector<Value>{
            static_cast<int64_t>(table_id),
            column.name,
            static_cast<int32_t>(column.type),
            static_cast<int32_t>(column.length),
            static_cast<int32_t>(i),
        });
        auto insert_column_result = dabbadb_columns_.insertRow(column_row, txn);
        if (insert_column_result.isErr()) {
            return Result<void>::err(insert_column_result.error());
        }
    }

    return Result<void>::ok();
}

Result<std::vector<std::string>> SystemCatalog::listTables(transaction::Transaction* txn) {
    if (txn) {
        auto locked = txn->lock(transaction::Resource::catalog(), transaction::LockMode::S);
        if (locked.isErr()) return Result<std::vector<std::string>>::err(locked.error());
    }
    std::vector<std::string> names;
    for (auto it = dabbadb_tables_.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        if (row_result.isErr()) {
            return Result<std::vector<std::string>>::err(row_result.error());
        }
        names.push_back(std::get<std::string>(row_result.value().get(PGT_TABLE_NAME)));
    }
    return Result<std::vector<std::string>>::ok(std::move(names));
}

Result<TableInfo> SystemCatalog::getTableInfo(const std::string& table_name, transaction::Transaction* txn) {
    if (txn) {
        auto locked = txn->lock(transaction::Resource::catalog(), transaction::LockMode::S);
        if (locked.isErr()) return Result<TableInfo>::err(locked.error());
    }
    TableInfo info;
    bool      found = false;

    for (auto it = dabbadb_tables_.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        if (row_result.isErr()) {
            return Result<TableInfo>::err(row_result.error());
        }
        const Row& row = row_result.value();
        if (std::get<std::string>(row.get(PGT_TABLE_NAME)) == table_name) {
            info.table_id   = static_cast<LogicalPageId>(std::get<int64_t>(row.get(PGT_TABLE_ID)));
            info.table_name = table_name;
            info.file_name  = std::get<std::string>(row.get(PGT_FILE_NAME));
            found           = true;
            break;
        }
    }

    if (!found) {
        return Result<TableInfo>::err(
            Error::tableNotFound("No table named '" + table_name + "' is registered"));
    }

    // (ordinal_position, ColumnInfo) pairs, sorted below into declaration order.
    std::vector<std::pair<int32_t, ColumnInfo>> ordered_columns;
    for (auto it = dabbadb_columns_.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        if (row_result.isErr()) {
            return Result<TableInfo>::err(row_result.error());
        }
        const Row& row = row_result.value();
        if (static_cast<LogicalPageId>(std::get<int64_t>(row.get(PGC_TABLE_ID))) != info.table_id) {
            continue;
        }

        ColumnInfo column_info;
        column_info.name   = std::get<std::string>(row.get(PGC_COLUMN_NAME));
        column_info.type   = static_cast<ColumnType>(std::get<int32_t>(row.get(PGC_COLUMN_TYPE)));
        column_info.length = static_cast<uint32_t>(std::get<int32_t>(row.get(PGC_COLUMN_LENGTH)));
        const int32_t ordinal = std::get<int32_t>(row.get(PGC_ORDINAL_POSITION));
        ordered_columns.emplace_back(ordinal, std::move(column_info));
    }

    std::sort(ordered_columns.begin(), ordered_columns.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    info.columns.reserve(ordered_columns.size());
    for (auto& [ordinal, column_info] : ordered_columns) {
        (void)ordinal;
        info.columns.push_back(std::move(column_info));
    }

    return Result<TableInfo>::ok(std::move(info));
}

} // namespace catalog
