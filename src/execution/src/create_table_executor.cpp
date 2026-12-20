// src/execution/src/create_table_executor.cpp
#include "execution/executors/create_table_executor.h"

#include "access_method/heap/table_heap.h"

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::TableHeap;
using access_method::Value;
using storage::Error;
using storage::Result;

CreateTableExecutor::CreateTableExecutor(ExecutionContext* context, const CreateTablePlanNode* plan)
    : AbstractExecutor(context), plan_(plan) {}

Result<void> CreateTableExecutor::init() {
    emitted_     = false;
    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> CreateTableExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(Error::executorNotInitialized(
            "CreateTableExecutor::next() called before init()"));
    }
    if (emitted_) {
        return Result<bool>::ok(false);
    }

    if (auto* txn = context()->transaction()) {
        auto locked = txn->lock(transaction::Resource::catalog(), transaction::LockMode::X);
        if (locked.isErr()) return Result<bool>::err(locked.error());
    }
    auto existing = context()->catalog().getTableInfo(plan_->tableName(), context()->transaction());
    if (existing.isOk()) {
        return Result<bool>::err(
            Error::duplicateTable("Table '" + plan_->tableName() + "' already exists"));
    }
    if (existing.error().code != Error::Code::TableNotFound) {
        return Result<bool>::err(existing.error());
    }

    auto heap_result = TableHeap::create(context()->bufferPool(), plan_->tableSchema(),
                                         plan_->fileName());
    if (heap_result.isErr()) {
        return Result<bool>::err(heap_result.error());
    }
    TableHeap heap = heap_result.take();
    if (auto* txn = context()->transaction()) {
        auto locked = txn->lock(transaction::Resource::tableLock(heap.tableId()), transaction::LockMode::X);
        if (locked.isErr()) return Result<bool>::err(locked.error());
    }

    auto register_result = context()->catalog().registerTable(
        plan_->tableName(), plan_->fileName(), heap.tableId(), plan_->tableSchema(), context()->transaction());
    if (register_result.isErr()) {
        return Result<bool>::err(register_result.error());
    }

    emitted_ = true;
    out->row = Row(std::vector<Value>{int64_t{0}});
    out->rid = RID{};
    return Result<bool>::ok(true);
}

} // namespace execution
