#pragma once

#include "access_method/heap/table_heap.h"
#include "access_method/schema/column.h"
#include "access_method/schema/schema.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/result.h"
#include "storage/page_directory/page_directory.h"

#include <cstdint>
#include <string>
#include <vector>

namespace catalog {

// Backing file for both system tables (see bootstrap() for why they share one
// file and one pair of fixed header page ids).
inline constexpr const char* SYSTEM_CATALOG_FILE_NAME = "system";

// One column's catalog-visible metadata, in declared (ordinal) order.
struct ColumnInfo {
    std::string                name;
    access_method::ColumnType  type;
    uint32_t                   length = 0; // CHAR/VARCHAR width; 0 for other types
};

// Everything the catalog knows about one table.
struct TableInfo {
    storage::LogicalPageId  table_id = storage::INVALID_LOGICAL_PAGE_ID; // the table's TableHeap header page id
    std::string             table_name;
    std::string             file_name; // backing file name, for TableHeap::open
    std::vector<ColumnInfo> columns;   // sorted by ordinal (declaration) order
};

// The system catalog: two heap tables (dabbadb_tables, dabbadb_columns) recording every
// other table's name, backing file, and schema. It does not create table
// files itself — callers create a table's TableHeap directly, then call
// registerTable() to make it discoverable.
//
// dabbadb_tables and dabbadb_columns are themselves ordinary TableHeaps, living in the
// shared file SYSTEM_CATALOG_FILE_NAME at fixed, well-known header page ids
// (see system_catalog.cpp). This solves the same bootstrap problem a
// catalog-of-catalogs would otherwise have: there is nowhere to look up where
// dabbadb_tables lives except a convention fixed at compile time.
class SystemCatalog {
public:
    // An invalid sentinel, required so Result<SystemCatalog> can
    // value-initialize (see TableHeap for the same pattern).
    SystemCatalog() = default;

    // Creates dabbadb_tables and dabbadb_columns on a brand-new, empty database. Fails
    // with CatalogCorrupted if page_directory.pageCount() != 0 — bootstrap()
    // must be the very first thing done against a fresh PageDirectory, since
    // it relies on landing on fixed logical page ids.
    static storage::Result<SystemCatalog> bootstrap(storage::BufferPoolManager&    bpm,
                                                      const storage::PageDirectory& page_directory);

    // Reopens the catalog of an existing database via its fixed header page
    // ids. Fails with CatalogCorrupted if either system table is missing or
    // corrupted.
    static storage::Result<SystemCatalog> open(storage::BufferPoolManager& bpm);

    // Records a table that the caller already created via
    // access_method::TableHeap::create(bpm, schema, file_name). Fails with
    // DuplicateTable if table_name is already registered.
    storage::Result<void> registerTable(const std::string&           table_name,
                                         const std::string&           file_name,
                                         storage::LogicalPageId        table_id,
                                         const access_method::Schema& schema,
                                         transaction::Transaction* txn = nullptr);

    // The catalog's own two tables (dabbadb_tables, dabbadb_columns) described like any other
    // table. They are never registered in dabbadb_tables, so listTables() does not return
    // them; this is the only place their ids, file and columns are reported.
    static std::vector<TableInfo> systemTables();

    // Every registered table's name, in catalog scan order.
    storage::Result<std::vector<std::string>> listTables(transaction::Transaction* txn = nullptr);

    // Full metadata for one table. Fails with TableNotFound if table_name
    // isn't registered.
    storage::Result<TableInfo> getTableInfo(const std::string& table_name, transaction::Transaction* txn = nullptr);

private:
    SystemCatalog(access_method::TableHeap dabbadb_tables, access_method::TableHeap dabbadb_columns);

    access_method::TableHeap dabbadb_tables_;
    access_method::TableHeap dabbadb_columns_;
};

} // namespace catalog
