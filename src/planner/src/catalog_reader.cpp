// src/planner/src/catalog_reader.cpp
#include "planner/catalog_reader.h"

namespace planner {

storage::Result<catalog::TableInfo> SystemCatalogReader::getTableInfo(const std::string& table_name) {
    return catalog_->getTableInfo(table_name, transaction_);
}

} // namespace planner
