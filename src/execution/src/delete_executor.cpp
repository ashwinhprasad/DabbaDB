// src/execution/src/delete_executor.cpp
#include "execution/executors/delete_executor.h"

#include "access_method/schema/row.h"

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::Value;
using storage::Error;
using storage::Result;

DeleteExecutor::DeleteExecutor(ExecutionContext* context, const DeletePlanNode* plan,
                               AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> DeleteExecutor::init() {
    if (auto* txn = context()->transaction()) {
        auto locked = txn->lock(transaction::Resource::tableLock(plan_->table().table_id), transaction::LockMode::IX);
        if (locked.isErr()) return locked;
    }
    auto heap_result = context()->tableHeap(plan_->table());
    if (heap_result.isErr()) {
        return Result<void>::err(heap_result.error());
    }
    heap_ = heap_result.take();

    pending_.clear();
    emitted_ = false;

    auto child_result = child_->init();
    if (child_result.isErr()) {
        return child_result;
    }

    Tuple tuple;
    for (;;) {
        auto has_tuple = child_->next(&tuple);
        if (has_tuple.isErr()) {
            return Result<void>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            break;
        }
        pending_.push_back(tuple.rid);
    }

    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> DeleteExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("DeleteExecutor::next() called before init()"));
    }
    if (emitted_) {
        return Result<bool>::ok(false);
    }

    int64_t deleted = 0;
    for (const RID& rid : pending_) {
        auto delete_result = heap_->deleteRow(rid, context()->transaction());
        if (delete_result.isErr()) {
            return Result<bool>::err(delete_result.error());
        }
        ++deleted;
    }

    emitted_ = true;
    out->row = Row(std::vector<Value>{deleted});
    out->rid = RID{};
    return Result<bool>::ok(true);
}

} // namespace execution
