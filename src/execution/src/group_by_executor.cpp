// src/execution/src/group_by_executor.cpp
#include "execution/executors/group_by_executor.h"

#include "execution/value_compare.h"

#include <variant>

namespace execution {

using access_method::ColumnType;
using access_method::RID;
using access_method::Row;
using access_method::Value;
using storage::Error;
using storage::Result;

namespace {

int64_t asInt64(const Value& value) {
    return std::holds_alternative<int32_t>(value) ? static_cast<int64_t>(std::get<int32_t>(value))
                                                  : std::get<int64_t>(value);
}

double asDouble(const Value& value) {
    if (std::holds_alternative<double>(value)) { return std::get<double>(value); }
    return static_cast<double>(asInt64(value));
}

} // namespace

GroupByExecutor::GroupByExecutor(ExecutionContext* context, const GroupByPlanNode* plan,
                                 AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

Result<void> GroupByExecutor::init() {
    group_keys_.clear();
    accumulators_.clear();
    pending_keys_.clear();
    has_pending_ = false;
    done_        = false;
    initialized_ = false;

    auto child_result = child_->init();
    if (child_result.isErr()) {
        return child_result;
    }
    initialized_ = true;
    return Result<void>::ok();
}

Result<std::vector<Value>> GroupByExecutor::evaluateKeys(const Tuple& tuple) const {
    using Out = Result<std::vector<Value>>;
    std::vector<Value> keys;
    keys.reserve(plan_->keys().size());
    for (const GroupKey& key : plan_->keys()) {
        auto value = key.expression->evaluate(tuple.row, child_->outputSchema());
        if (value.isErr()) {
            return Out::err(value.error());
        }
        keys.push_back(value.take());
    }
    return Out::ok(std::move(keys));
}

Result<bool> GroupByExecutor::sameGroup(const std::vector<Value>& keys) const {
    for (std::size_t i = 0; i < keys.size(); ++i) {
        auto ordering = compareValues(group_keys_[i], keys[i]);
        if (ordering.isErr()) {
            return Result<bool>::err(ordering.error());
        }
        if (ordering.value() != 0) {
            return Result<bool>::ok(false);
        }
    }
    return Result<bool>::ok(true);
}

void GroupByExecutor::beginGroup(std::vector<Value> keys) {
    group_keys_ = std::move(keys);
    accumulators_.assign(plan_->aggregates().size(), Accumulator{});
}

Result<void> GroupByExecutor::accumulate(const Tuple& tuple) {
    for (std::size_t i = 0; i < plan_->aggregates().size(); ++i) {
        const AggregateSpec& spec = plan_->aggregates()[i];
        Accumulator&         acc  = accumulators_[i];

        if (spec.kind == AggregateKind::CountStar) {
            ++acc.count;
            continue;
        }
        auto evaluated = spec.argument->evaluate(tuple.row, child_->outputSchema());
        if (evaluated.isErr()) {
            return Result<void>::err(evaluated.error());
        }
        const Value& value = evaluated.value();

        switch (spec.kind) {
            case AggregateKind::CountStar:
                break;
            case AggregateKind::Count:
                ++acc.count;
                break;
            case AggregateKind::Sum:
                if (spec.argument->returnType() == ColumnType::DOUBLE) {
                    acc.double_sum += asDouble(value);
                } else if (__builtin_add_overflow(acc.int_sum, asInt64(value), &acc.int_sum)) {
                    return Result<void>::err(Error::invalidRow("SUM overflowed INT64"));
                }
                break;
            case AggregateKind::Avg:
                acc.double_sum += asDouble(value);
                ++acc.count;
                break;
            case AggregateKind::Min:
            case AggregateKind::Max: {
                if (!acc.has_extreme) {
                    acc.extreme     = value;
                    acc.has_extreme = true;
                    break;
                }
                auto ordering = compareValues(value, acc.extreme);
                if (ordering.isErr()) {
                    return Result<void>::err(ordering.error());
                }
                if (spec.kind == AggregateKind::Min ? ordering.value() < 0 : ordering.value() > 0) {
                    acc.extreme = value;
                }
                break;
            }
        }
    }
    return Result<void>::ok();
}

Result<void> GroupByExecutor::finalize(Tuple* out) const {
    std::vector<Value> values = group_keys_;
    values.reserve(group_keys_.size() + accumulators_.size());

    for (std::size_t i = 0; i < accumulators_.size(); ++i) {
        const AggregateSpec& spec = plan_->aggregates()[i];
        const Accumulator&   acc  = accumulators_[i];

        switch (spec.kind) {
            case AggregateKind::CountStar:
            case AggregateKind::Count:
                values.push_back(Value{acc.count});
                break;
            case AggregateKind::Sum:
                if (spec.argument->returnType() == ColumnType::DOUBLE) {
                    values.push_back(Value{acc.double_sum});
                } else {
                    values.push_back(Value{acc.int_sum});
                }
                break;
            case AggregateKind::Avg:
                if (acc.count == 0) {
                    return Result<void>::err(Error::invalidRow(
                        "AVG over an empty input has no value (the engine has no NULLs)"));
                }
                values.push_back(Value{acc.double_sum / static_cast<double>(acc.count)});
                break;
            case AggregateKind::Min:
            case AggregateKind::Max:
                if (!acc.has_extreme) {
                    return Result<void>::err(Error::invalidRow(
                        std::string(spec.kind == AggregateKind::Min ? "MIN" : "MAX")
                        + " over an empty input has no value (the engine has no NULLs)"));
                }
                values.push_back(acc.extreme);
                break;
        }
    }

    out->row = Row(std::move(values));
    out->rid = RID{};
    return Result<void>::ok();
}

Result<bool> GroupByExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("GroupByExecutor::next() called before init()"));
    }
    if (done_) {
        return Result<bool>::ok(false);
    }

    const bool global   = plan_->keys().empty();
    bool       in_group = false;

    if (has_pending_) {
        beginGroup(std::move(pending_keys_));
        auto accumulated = accumulate(pending_);
        if (accumulated.isErr()) {
            return Result<bool>::err(accumulated.error());
        }
        has_pending_ = false;
        in_group     = true;
    }

    while (true) {
        Tuple tuple;
        auto  has_tuple = child_->next(&tuple);
        if (has_tuple.isErr()) {
            return Result<bool>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            break;
        }

        auto keys = evaluateKeys(tuple);
        if (keys.isErr()) {
            return Result<bool>::err(keys.error());
        }

        if (!in_group) {
            beginGroup(keys.take());
            in_group = true;
        } else if (!global) {
            auto same = sameGroup(keys.value());
            if (same.isErr()) {
                return Result<bool>::err(same.error());
            }
            if (!same.value()) {
                pending_      = std::move(tuple);
                pending_keys_ = keys.take();
                has_pending_  = true;
                break;
            }
        }

        auto accumulated = accumulate(tuple);
        if (accumulated.isErr()) {
            return Result<bool>::err(accumulated.error());
        }
    }

    if (!has_pending_) {
        done_ = true;
    }

    if (!in_group) {
        if (!global) {
            return Result<bool>::ok(false);
        }
        // An aggregate over no rows at all: only COUNT has a value for that.
        for (const AggregateSpec& spec : plan_->aggregates()) {
            if (spec.kind != AggregateKind::CountStar && spec.kind != AggregateKind::Count) {
                return Result<bool>::err(Error::invalidRow(
                    "An aggregate other than COUNT over an empty input has no value "
                    "(the engine has no NULLs)"));
            }
        }
        beginGroup({});
    }

    auto finalized = finalize(out);
    if (finalized.isErr()) {
        done_ = true;
        return Result<bool>::err(finalized.error());
    }
    return Result<bool>::ok(true);
}

} // namespace execution
