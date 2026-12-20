// src/execution/src/insert_executor.cpp
#include "execution/executors/insert_executor.h"

#include "execution/value_compare.h"

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::Schema;
using access_method::Value;
using storage::Error;
using storage::Result;

namespace {

// Brings every value into the exact Value alternative its column stores, so that
// a planner can write `Row({int32_t{1}, ...})` against a DOUBLE column without
// spelling the literal's type exactly. A wrong value count is left to
// Row::serialize, which reports it as InvalidRow with its own message.
Result<Row> coerceRowToSchema(const Row& row, const Schema& schema) {
    if (row.values().size() != schema.columnCount()) {
        return Result<Row>::err(Error::invalidRow(
            "Row has " + std::to_string(row.values().size()) + " values but the table has "
            + std::to_string(schema.columnCount()) + " columns"));
    }

    std::vector<Value> values;
    values.reserve(row.values().size());
    for (std::size_t index = 0; index < row.values().size(); ++index) {
        auto coerced = coerceTo(row.get(index), schema.columns()[index].type);
        if (coerced.isErr()) {
            return Result<Row>::err(Error::typeMismatch(
                "Column '" + schema.columns()[index].name + "': " + coerced.error().message));
        }
        values.push_back(coerced.take());
    }
    return Result<Row>::ok(Row(std::move(values)));
}

} // namespace

InsertExecutor::InsertExecutor(ExecutionContext* context, const InsertPlanNode* plan,
                               AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> InsertExecutor::init() {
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

    if (child_ != nullptr) {
        auto child_result = child_->init();
        if (child_result.isErr()) {
            return child_result;
        }
        // Drain the child completely before writing anything -- see the header.
        Tuple tuple;
        for (;;) {
            auto has_tuple = child_->next(&tuple);
            if (has_tuple.isErr()) {
                return Result<void>::err(has_tuple.error());
            }
            if (!has_tuple.value()) {
                break;
            }
            pending_.push_back(tuple.row);
        }
    } else {
        pending_ = plan_->rows();
    }

    initialized_ = true;
    return Result<void>::ok();
}

Result<bool> InsertExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("InsertExecutor::next() called before init()"));
    }
    if (emitted_) {
        return Result<bool>::ok(false);
    }

    const Schema& schema = plan_->table().schema;
    int64_t       inserted = 0;
    for (const Row& row : pending_) {
        auto coerced = coerceRowToSchema(row, schema);
        if (coerced.isErr()) {
            return Result<bool>::err(coerced.error());
        }
        auto insert_result = heap_->insertRow(coerced.value(), context()->transaction());
        if (insert_result.isErr()) {
            return Result<bool>::err(insert_result.error());
        }
        ++inserted;
    }

    emitted_ = true;
    out->row = Row(std::vector<Value>{inserted});
    out->rid = RID{};
    return Result<bool>::ok(true);
}

} // namespace execution
