// src/execution/src/nested_loop_join_executor.cpp
#include "execution/executors/nested_loop_join_executor.h"

#include "execution/value_compare.h"

#include <variant>

namespace execution {

using access_method::RID;
using access_method::Row;
using access_method::Value;
using storage::Error;
using storage::Result;

NestedLoopJoinExecutor::NestedLoopJoinExecutor(ExecutionContext*            context,
                                               const NestedLoopJoinPlanNode* plan,
                                               AbstractExecutor::Ref         left,
                                               AbstractExecutor::Ref         right)
    : AbstractExecutor(context), plan_(plan), left_(std::move(left)), right_(std::move(right)) {}

Result<void> NestedLoopJoinExecutor::init() {
    auto left_result = left_->init();
    if (left_result.isErr()) {
        return left_result;
    }
    auto right_result = right_->init();
    if (right_result.isErr()) {
        return right_result;
    }

    block_.clear();
    block_active_ = false;
    left_done_    = false;
    right_fresh_  = true;
    have_right_   = false;
    block_pos_    = 0;
    initialized_  = true;
    return Result<void>::ok();
}

Result<void> NestedLoopJoinExecutor::loadBlock() {
    block_.clear();
    Tuple tuple;
    while (block_.size() < plan_->blockSize()) {
        auto has_tuple = left_->next(&tuple);
        if (has_tuple.isErr()) {
            return Result<void>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            left_done_ = true;
            break;
        }
        block_.push_back(std::move(tuple));
    }
    return Result<void>::ok();
}

Result<bool> NestedLoopJoinExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(Error::executorNotInitialized(
            "NestedLoopJoinExecutor::next() called before init()"));
    }

    const access_method::Schema& output_schema = plan_->outputSchema();

    for (;;) {
        if (!block_active_) {
            if (left_done_) {
                return Result<bool>::ok(false);
            }
            auto load_result = loadBlock();
            if (load_result.isErr()) {
                return Result<bool>::err(load_result.error());
            }
            if (block_.empty()) {
                return Result<bool>::ok(false); // empty left: the right is never scanned
            }
            if (!right_fresh_) {
                auto rewind_result = right_->init();
                if (rewind_result.isErr()) {
                    return Result<bool>::err(rewind_result.error());
                }
            }
            right_fresh_  = false;
            block_active_ = true;
            have_right_   = false;
        }

        if (!have_right_) {
            auto has_tuple = right_->next(&right_tuple_);
            if (has_tuple.isErr()) {
                return has_tuple;
            }
            if (!has_tuple.value()) {
                block_active_ = false; // inner scan finished; load the next block
                continue;
            }
            have_right_ = true;
            block_pos_  = 0;
        }

        while (block_pos_ < block_.size()) {
            const Tuple& left_tuple = block_[block_pos_++];

            std::vector<Value> values;
            values.reserve(output_schema.columnCount());
            values.insert(values.end(), left_tuple.row.values().begin(),
                          left_tuple.row.values().end());
            values.insert(values.end(), right_tuple_.row.values().begin(),
                          right_tuple_.row.values().end());
            Row joined(std::move(values));

            if (plan_->predicate() != nullptr) {
                auto predicate_result = plan_->predicate()->evaluate(joined, output_schema);
                if (predicate_result.isErr()) {
                    return Result<bool>::err(predicate_result.error());
                }
                if (!std::holds_alternative<bool>(predicate_result.value())) {
                    return Result<bool>::err(Error::typeMismatch(
                        "A join predicate must evaluate to BOOLEAN, but it produced "
                        + typeNameOf(predicate_result.value())));
                }
                if (!std::get<bool>(predicate_result.value())) {
                    continue;
                }
            }

            out->row = std::move(joined);
            out->rid = RID{};
            return Result<bool>::ok(true);
        }

        have_right_ = false; // this right tuple has met the whole block
    }
}

} // namespace execution
