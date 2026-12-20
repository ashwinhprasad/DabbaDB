// src/planner/include/planner/logical_optimizer.h
#pragma once

#include "planner/logical_plan.h"

#include <memory>
#include <vector>

namespace planner {

// One logical-to-logical rewrite. It takes ownership of a plan and returns an equivalent
// one (same output columns, same rows), usually cheaper to execute.
//
// A rule must be safe to run on any plan the logical planner produces, on the output of
// any other rule, and on its own output (running it twice changes nothing).
class OptimizerRule {
public:
    virtual ~OptimizerRule() = default;

    virtual const char*    name() const = 0;
    virtual LogicalPlanRef apply(LogicalPlanRef plan) const = 0;
};

// Moves each WHERE filter and join condition as close to the scans as it can go.
//
//   * A filter is split on its top-level ANDs and each piece sinks to the lowest
//     node that still has all the columns it reads.
//   * A piece spanning both sides of a join becomes (part of) that join's condition,
//     so `FROM a, b WHERE a.x = b.y` turns a cross join into an inner join.
//   * Pieces never cross a Project or Distinct, and an OR is never split.
//   * Stacked filters merge as a side effect.
//
// Update and Delete are only rewritten inside their child (a Scan under an optional
// Filter), whose shape is unchanged.
class PredicatePushdown final : public OptimizerRule {
public:
    const char*    name() const override { return "predicate-pushdown"; }
    LogicalPlanRef apply(LogicalPlanRef plan) const override;
};

// Narrows what flows into each join: a join input that produces columns nothing above
// reads gets a Project of just the needed ones on top of it.
//
// The outermost Project of a SELECT is never altered (it defines the result). A plan
// without a join is left as it is: with no way to tell a Scan which columns to decode,
// a Project directly over it would only add work. Update and Delete are never touched,
// since they need whole rows.
class ProjectionPushdown final : public OptimizerRule {
public:
    const char*    name() const override { return "projection-pushdown"; }
    LogicalPlanRef apply(LogicalPlanRef plan) const override;
};

// An ordered pipeline of rules.
class LogicalOptimizer {
public:
    LogicalOptimizer& addRule(std::unique_ptr<OptimizerRule> rule);

    LogicalPlanRef optimize(LogicalPlanRef plan) const;

    // The rules DabbaDB runs by default, in order: predicate pushdown first (so the
    // filters are in place), then projection pushdown (which must see them to know
    // which columns they read). New rules are registered here.
    static LogicalOptimizer standard();

private:
    std::vector<std::unique_ptr<OptimizerRule>> rules_;
};

// Runs the standard pipeline: the step between planLogical() and the physical planner.
LogicalPlanRef optimizeLogical(LogicalPlanRef plan);

} // namespace planner
