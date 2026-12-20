// src/planner/src/logical_optimizer.cpp
#include "planner/logical_optimizer.h"

#include <utility>

namespace planner {

LogicalOptimizer& LogicalOptimizer::addRule(std::unique_ptr<OptimizerRule> rule) {
    rules_.push_back(std::move(rule));
    return *this;
}

LogicalPlanRef LogicalOptimizer::optimize(LogicalPlanRef plan) const {
    for (const auto& rule : rules_) {
        plan = rule->apply(std::move(plan));
    }
    return plan;
}

LogicalOptimizer LogicalOptimizer::standard() {
    LogicalOptimizer optimizer;
    optimizer.addRule(std::make_unique<PredicatePushdown>());
    optimizer.addRule(std::make_unique<ProjectionPushdown>());
    return optimizer;
}

LogicalPlanRef optimizeLogical(LogicalPlanRef plan) {
    return LogicalOptimizer::standard().optimize(std::move(plan));
}

} // namespace planner
