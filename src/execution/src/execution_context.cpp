// src/execution/src/execution_context.cpp
#include "execution/execution_context.h"

#include <unistd.h>

#include <system_error>

namespace execution {

using access_method::TableHeap;
using storage::Result;

ExecutionContext::ExecutionContext(storage::BufferPoolManager& buffer_pool,
                                   catalog::SystemCatalog&     catalog,
                                   std::filesystem::path       temp_dir,
                                   transaction::Transaction* txn, std::shared_ptr<HeapCache> heaps)
    : buffer_pool_(buffer_pool), catalog_(catalog), temp_dir_(std::move(temp_dir)),
      heaps_(heaps ? std::move(heaps) : std::make_shared<HeapCache>()), transaction_(txn) {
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
    std::lock_guard lock(heaps_->mutex);
    auto existing = heaps_->heaps.find(table_ref.table_id);
    if (existing != heaps_->heaps.end()) {
        return Result<TableHeap*>::ok(&existing->second);
    }

    auto heap_result = TableHeap::open(buffer_pool_, table_ref.table_id, table_ref.file_name);
    if (heap_result.isErr()) {
        return Result<TableHeap*>::err(heap_result.error());
    }

    auto inserted = heaps_->heaps.emplace(table_ref.table_id, heap_result.take());
    return Result<TableHeap*>::ok(&inserted.first->second);
}

} // namespace execution
