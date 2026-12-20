// src/execution/include/execution/executors/group_by_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/group_by_plan_node.h"

#include <cstdint>
#include <vector>

namespace execution {

// Streaming aggregation over input that is already sorted on the group keys.
//
// The plan node puts a SortPlanNode (external merge sort) under this executor, so
// every group arrives contiguously and the executor only has to notice when the key
// changes. Its memory use is one group's accumulators plus one look-ahead tuple, no
// matter how many groups or rows there are; all spilling is the sort's.
//
// next() consumes child tuples until the key differs from the current group's. That
// tuple is held back as the first of the next group, and the finished group is
// emitted: the key values, then one value per aggregate. Keys are compared with
// compareValues(), never Value::operator==.
//
// With no keys the whole child is one group and exactly one tuple is produced. Over
// an empty child that tuple holds zeros if every aggregate is a COUNT; otherwise
// there is no sensible value (the engine has no NULLs) and next() fails with
// InvalidRow. With keys, an empty child produces no tuples.
//
// SUM over integers fails with InvalidRow if it overflows INT64. The output RID is
// cleared.
class GroupByExecutor final : public AbstractExecutor {
public:
    GroupByExecutor(ExecutionContext* context, const GroupByPlanNode* plan,
                    AbstractExecutor::Ref child);

    storage::Result<void> init() override;
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    struct Accumulator {
        int64_t              count = 0;
        int64_t              int_sum = 0;
        double               double_sum = 0.0;
        access_method::Value extreme;
        bool                 has_extreme = false;
    };

    storage::Result<std::vector<access_method::Value>> evaluateKeys(const Tuple& tuple) const;
    storage::Result<bool> sameGroup(const std::vector<access_method::Value>& keys) const;
    void                  beginGroup(std::vector<access_method::Value> keys);
    storage::Result<void> accumulate(const Tuple& tuple);
    storage::Result<void> finalize(Tuple* out) const;

    const GroupByPlanNode* plan_;
    AbstractExecutor::Ref  child_;

    std::vector<access_method::Value> group_keys_;
    std::vector<Accumulator>          accumulators_;

    Tuple                             pending_;
    std::vector<access_method::Value> pending_keys_;
    bool                              has_pending_ = false;

    bool done_        = false;
    bool initialized_ = false;
};

} // namespace execution
