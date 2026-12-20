// src/planner/src/predicate_pushdown.cpp
#include "planner/logical_optimizer.h"

#include "plan_rewrite.h"

#include <utility>

namespace planner {

namespace {

using Conjuncts = std::vector<LogicalExprRef>;

LogicalPlanRef withPending(LogicalPlanRef node, Conjuncts pending) {
    if (pending.empty()) {
        return node;
    }
    return std::make_unique<LogicalFilter>(std::move(node), conjoin(std::move(pending)));
}

LogicalPlanRef push(LogicalPlanRef node, Conjuncts pending);

// Rewrites below `node` without carrying anything down, then puts `pending` back on top.
LogicalPlanRef pushBarrier(LogicalPlanRef node, Conjuncts pending) {
    std::vector<LogicalPlanRef> children = node->releaseChildren();
    for (LogicalPlanRef& child : children) {
        child = push(std::move(child), {});
    }
    return withPending(withChildren(std::move(node), std::move(children)), std::move(pending));
}

LogicalPlanRef pushThroughJoin(LogicalPlanRef node, Conjuncts pending) {
    auto& join = static_cast<LogicalJoin&>(*node);

    // The join's own condition goes first, so the order is stable from run to run.
    Conjuncts all;
    splitConjuncts(std::move(join.condition), all);
    for (LogicalExprRef& conjunct : pending) {
        all.push_back(std::move(conjunct));
    }

    std::vector<LogicalPlanRef> children = node->releaseChildren();
    const std::set<ColumnId>    left_ids  = outputIds(*children[0]);
    const std::set<ColumnId>    right_ids = outputIds(*children[1]);

    Conjuncts left, right, stay;
    for (LogicalExprRef& conjunct : all) {
        std::set<ColumnId> ids;
        collectColumns(*conjunct, ids);
        if (ids.empty()) {
            stay.push_back(std::move(conjunct));
        } else if (coveredBy(ids, left_ids)) {
            left.push_back(std::move(conjunct));
        } else if (coveredBy(ids, right_ids)) {
            right.push_back(std::move(conjunct));
        } else {
            stay.push_back(std::move(conjunct));
        }
    }

    LogicalPlanRef new_left  = push(std::move(children[0]), std::move(left));
    LogicalPlanRef new_right = push(std::move(children[1]), std::move(right));

    LogicalExprRef condition = conjoin(std::move(stay));
    const JoinType type      = condition != nullptr ? JoinType::Inner : JoinType::Cross;
    return std::make_unique<LogicalJoin>(type, std::move(new_left), std::move(new_right),
                                         std::move(condition));
}

LogicalPlanRef push(LogicalPlanRef node, Conjuncts pending) {
    switch (node->kind) {
        case LogicalPlanKind::Sort: {
            // Filtering and sorting commute, and sorting fewer rows is cheaper.
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return withChild(std::move(node), push(std::move(child), std::move(pending)));
        }
        case LogicalPlanKind::Filter: {
            auto& filter = static_cast<LogicalFilter&>(*node);
            splitConjuncts(std::move(filter.predicate), pending);
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return push(std::move(child), std::move(pending));
        }
        case LogicalPlanKind::Join:
            return pushThroughJoin(std::move(node), std::move(pending));
        case LogicalPlanKind::Scan:
            return withPending(std::move(node), std::move(pending));
        case LogicalPlanKind::Project:
        case LogicalPlanKind::Distinct:
        case LogicalPlanKind::Aggregate:
        case LogicalPlanKind::Update:
        case LogicalPlanKind::Delete:
            return pushBarrier(std::move(node), std::move(pending));
        case LogicalPlanKind::Insert:
        case LogicalPlanKind::CreateTable:
        case LogicalPlanKind::DropTable:
            return withPending(std::move(node), std::move(pending));
    }
    return node;
}

} // namespace

LogicalPlanRef PredicatePushdown::apply(LogicalPlanRef plan) const {
    return push(std::move(plan), {});
}

} // namespace planner
