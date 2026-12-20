// src/execution/src/update_executor.cpp
#include "execution/executors/update_executor.h"

#include "execution/value_compare.h"

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Error;
using storage::Result;

UpdateExecutor::UpdateExecutor(ExecutionContext* context, const UpdatePlanNode* plan,
                               AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> UpdateExecutor::init() {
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

    // Drain the whole child before writing anything -- see the header for why
    // this is the fix for the Halloween problem and not merely a convenience.
    Tuple tuple;
    for (;;) {
        auto has_tuple = child_->next(&tuple);
        if (has_tuple.isErr()) {
            return Result<void>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            break;
        }
        pending_.push_back(tuple);
    }

    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> UpdateExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("UpdateExecutor::next() called before init()"));
    }
    if (emitted_) {
        return Result<bool>::ok(false);
    }

    const Schema& schema  = plan_->table().schema;
    int64_t       updated = 0;

    for (const Tuple& old : pending_) {
        // Start from the old row so unmentioned columns keep their values, and
        // evaluate every SET against that old row so assignments do not see each
        // other's results.
        std::vector<Value> values = old.row.values();

        for (const auto& clause : plan_->setClauses()) {
            auto value_result = clause.expression->evaluate(old.row, schema);
            if (value_result.isErr()) {
                return Result<bool>::err(value_result.error());
            }
            auto coerced = coerceTo(value_result.value(),
                                    schema.columns()[clause.column_index].type);
            if (coerced.isErr()) {
                return Result<bool>::err(Error::typeMismatch(
                    "Column '" + schema.columns()[clause.column_index].name + "': "
                    + coerced.error().message));
            }
            values[clause.column_index] = coerced.take();
        }

        auto update_result = heap_->updateRow(old.rid, Row(std::move(values)), context()->transaction());
        if (update_result.isErr()) {
            return Result<bool>::err(update_result.error());
        }
        ++updated;
    }

    emitted_ = true;
    out->row = Row(std::vector<Value>{updated});
    out->rid = RID{};
    return Result<bool>::ok(true);
}

} // namespace execution
