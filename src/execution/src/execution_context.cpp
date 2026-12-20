// src/execution/src/execution_context.cpp
#include "execution/execution_context.h"

#include <unistd.h>

#include <system_error>

namespace execution {

using access_method::TableHeap;
using storage::Result;

ExecutionContext::ExecutionContext(storage::BufferPoolManager& buffer_pool,
                                   catalog::SystemCatalog&     catalog,
                                   std::filesystem::path       temp_dir)
    : buffer_pool_(buffer_pool), catalog_(catalog), temp_dir_(std::move(temp_dir)) {
    if (temp_dir_.empty()) {
        temp_dir_ = std::filesystem::temp_directory_path()
                    / ("dabbadb_tmp_" + std::to_string(::getpid()));
    }
}

Result<std::filesystem::path> ExecutionContext::newTempPath(const std::string& prefix) {
    std::error_code ec;
    std::filesystem::create_directories(temp_dir_, ec);
    if (ec) {
        return Result<std::filesystem::path>::err(storage::Error::fileOpenFailed(
            "Cannot create " + temp_dir_.string() + ": " + ec.message()));
    }
    return Result<std::filesystem::path>::ok(
        temp_dir_ / (prefix + "_" + std::to_string(next_temp_id_++) + ".run"));
}

Result<TableHeap*> ExecutionContext::tableHeap(const TableRef& table_ref) {
    auto existing = heaps_.find(table_ref.table_id);
    if (existing != heaps_.end()) {
        return Result<TableHeap*>::ok(&existing->second);
    }

    auto heap_result = TableHeap::open(buffer_pool_, table_ref.table_id, table_ref.file_name);
    if (heap_result.isErr()) {
        return Result<TableHeap*>::err(heap_result.error());
    }

    auto inserted = heaps_.emplace(table_ref.table_id, heap_result.take());
    return Result<TableHeap*>::ok(&inserted.first->second);
}

} // namespace execution
