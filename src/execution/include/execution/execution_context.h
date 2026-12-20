// src/execution/include/execution/execution_context.h
#pragma once

#include "access_method/heap/table_heap.h"
#include "catalog/system_catalog.h"
#include "execution/plan_common.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/result.h"
#include "storage/page_directory/page_directory.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace execution {

// Shared by all concurrent statement contexts for one database. Entries have
// stable addresses; only cache lookup/open is serialized, never query execution.
struct HeapCache {
    std::mutex mutex;
    std::unordered_map<storage::LogicalPageId, access_method::TableHeap> heaps;
};

// The per-query environment every executor is handed: the buffer pool, the
// catalog, and the one authoritative TableHeap per table.
//
// Concurrent contexts share HeapCache so each table has one append target and
// append mutex. The transaction context is always statement-local.
//
// LIFETIME: heaps are handed out as raw non-owning pointers into heaps_.
// std::unordered_map is node-based and keeps references stable across insertion,
// which is why this is not a std::vector. The ExecutionContext must outlive every
// executor tree built against it: a SeqScanExecutor's TableIterator borrows a
// `const Schema*` pointing into the cached TableHeap.
//
// THREAD SAFETY: none. One ExecutionContext per thread, per query.
class ExecutionContext {
public:
    // `temp_dir` is where pipeline-breaking operators (SortExecutor) spill. It is
    // created on first use. The default is a per-process directory under the system
    // temp path, so a context built without one still works.
    ExecutionContext(storage::BufferPoolManager& buffer_pool, catalog::SystemCatalog& catalog,
                     std::filesystem::path temp_dir = {}, transaction::Transaction* txn = nullptr,
                     std::shared_ptr<HeapCache> heaps = {});
    transaction::Transaction* transaction() const { return transaction_; }

    // Non-copyable and non-movable: raw pointers into heaps_ escape to executors.
    ExecutionContext(const ExecutionContext&)            = delete;
    ExecutionContext& operator=(const ExecutionContext&) = delete;
    ExecutionContext(ExecutionContext&&)                 = delete;
    ExecutionContext& operator=(ExecutionContext&&)      = delete;

    storage::BufferPoolManager& bufferPool() { return buffer_pool_; }
    catalog::SystemCatalog&     catalog()    { return catalog_; }

    // The single TableHeap for `table_ref`, opening it on first use. The returned
    // pointer stays valid for this ExecutionContext's lifetime and is never null
    // on success. Fails with whatever TableHeap::open returns -- TableCorrupted,
    // InvalidLogicalPageId, and so on.
    storage::Result<access_method::TableHeap*> tableHeap(const TableRef& table_ref);

    const std::filesystem::path& tempDir() const { return temp_dir_; }

    // A fresh, unused file path inside tempDir(), creating the directory if needed.
    // The counter makes every path unique for this context's lifetime, so several
    // spilling operators in one query never collide. The caller owns the file and
    // must delete it.
    storage::Result<std::filesystem::path> newTempPath(const std::string& prefix);

private:
    storage::BufferPoolManager& buffer_pool_;
    catalog::SystemCatalog&     catalog_;
    std::filesystem::path       temp_dir_;
    uint64_t                    next_temp_id_ = 0;

    // Keyed by table_id -- the header page id, which is a table's true identity.
    std::shared_ptr<HeapCache> heaps_;
    transaction::Transaction* transaction_;
};

} // namespace execution
