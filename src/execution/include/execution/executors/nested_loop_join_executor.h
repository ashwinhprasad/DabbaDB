// src/execution/include/execution/executors/nested_loop_join_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/nested_loop_join_plan_node.h"

#include <cstddef>
#include <vector>

namespace execution {

// Inner join by block nested loop.
//
// Up to plan->blockSize() outer (left) tuples are buffered, then the inner
// (right) child is scanned once against the whole block. When the inner child
// runs out, the next block is loaded and the inner child is rewound with init().
// The inner child is therefore scanned ceil(|left| / block_size) times rather
// than |left| times.
//
// The block is counted in tuples, not pages: the executor sees tuples, never
// buffer-pool pages.
//
// ORDER: output is grouped by inner tuple within each block -- for each right
// tuple, every matching left tuple of the block -- so it is not left-major
// unless the block holds the whole left input. Callers must not rely on it.
//
// The output RID is cleared: a joined tuple has no storage identity.
class NestedLoopJoinExecutor final : public AbstractExecutor {
public:
    NestedLoopJoinExecutor(ExecutionContext* context, const NestedLoopJoinPlanNode* plan,
                           AbstractExecutor::Ref left, AbstractExecutor::Ref right);

    storage::Result<void> init() override;

    // A predicate error propagates; a non-BOOLEAN predicate result fails with
    // TypeMismatch, as in FilterExecutor.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    // Refills block_ from the left child. Sets left_done_ when it runs dry.
    storage::Result<void> loadBlock();

    const NestedLoopJoinPlanNode* plan_;
    AbstractExecutor::Ref         left_;
    AbstractExecutor::Ref         right_;

    std::vector<Tuple> block_;
    bool               block_active_ = false; // block_ is loaded and the inner scan is underway
    bool               left_done_    = false; // the left child has no more tuples
    bool               right_fresh_  = false; // right_ was just init()ed; no rewind needed

    Tuple       right_tuple_;
    bool        have_right_ = false; // right_tuple_ is being matched against block_
    std::size_t block_pos_  = 0;     // next block_ entry to pair with right_tuple_

    bool initialized_ = false;
};

} // namespace execution
