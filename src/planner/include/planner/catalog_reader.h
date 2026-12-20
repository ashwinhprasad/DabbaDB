// src/planner/include/planner/catalog_reader.h
#pragma once

#include "catalog/system_catalog.h"
#include "storage/common/result.h"

#include <string>

namespace planner {

// The only thing the binder needs from the catalog: look a table up by name.
//
// An interface rather than a SystemCatalog& so that planner tests can run against an
// in-memory fake, with no disk, buffer pool or page directory.
class CatalogReader {
public:
    virtual ~CatalogReader() = default;

    // Fails with Error::Code::TableNotFound if the table is not registered; any other
    // error code means the catalog itself failed.
    virtual storage::Result<catalog::TableInfo> getTableInfo(const std::string& table_name) = 0;
};

// Adapts the real SystemCatalog. Every lookup is a full scan of dabbadb_tables/dabbadb_columns,
// which is why the Binder caches the result per table for the life of one statement.
class SystemCatalogReader final : public CatalogReader {
public:
    explicit SystemCatalogReader(catalog::SystemCatalog& catalog, transaction::Transaction* txn = nullptr)
        : catalog_(&catalog), transaction_(txn) {}

    storage::Result<catalog::TableInfo> getTableInfo(const std::string& table_name) override;

private:
    catalog::SystemCatalog* catalog_;
    transaction::Transaction* transaction_;
};

} // namespace planner
