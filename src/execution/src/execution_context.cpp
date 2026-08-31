// src/execution/src/execution_context.cpp
#include "execution/execution_context.h"

namespace execution {

using access_method::TableHeap;
using storage::Result;

ExecutionContext::ExecutionContext(storage::BufferPoolManager& buffer_pool,
                                   catalog::SystemCatalog&     catalog)
    : buffer_pool_(buffer_pool), catalog_(catalog) {}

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
