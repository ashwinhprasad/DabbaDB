// src/planner/src/projection_pushdown.cpp
#include "planner/logical_optimizer.h"

#include "plan_rewrite.h"

#include <string>
#include <utility>

namespace planner {

namespace {

using ColumnSet = std::set<ColumnId>;

LogicalPlanRef prune(LogicalPlanRef node, const ColumnSet& required);

// Puts a Project of just the `required` columns over `child`, when that drops something.
// Nothing is dropped from a child with a computed column (no source to name it by), and
// at least one column is always kept so the Project is never empty.
LogicalPlanRef narrow(LogicalPlanRef child, const ColumnSet& required) {
    const std::vector<LogicalColumn>& output = child->output();

    std::vector<std::size_t> keep;
    for (std::size_t i = 0; i < output.size(); ++i) {
        if (!output[i].source.has_value()) {
            return child;
        }
        if (required.count(*output[i].source) != 0) {
            keep.push_back(i);
        }
    }
    if (keep.empty() && !output.empty()) {
        keep.push_back(0);
    }
    if (keep.size() == output.size()) {
        return child;
    }

    std::vector<LogicalExprRef> exprs;
    std::vector<std::string>    names;
    for (std::size_t i : keep) {
        const LogicalColumn& column = output[i];
        exprs.push_back(std::make_unique<LogicalColumnRef>(*column.source, column.qualifier,
                                                           column.name, column.type,
                                                           column.length));
        names.push_back(column.name);
    }
    return std::make_unique<LogicalProject>(std::move(child), std::move(exprs), std::move(names));
}

LogicalPlanRef pruneJoin(LogicalPlanRef node, const ColumnSet& required) {
    auto& join = static_cast<LogicalJoin&>(*node);

    ColumnSet need = required;
    if (join.condition != nullptr) {
        collectColumns(*join.condition, need);
    }

    std::vector<LogicalPlanRef> children = node->releaseChildren();
    for (LogicalPlanRef& child : children) {
        const ColumnSet own = outputIds(*child);
        ColumnSet       wanted;
        for (const ColumnId& id : need) {
            if (own.count(id) != 0) {
                wanted.insert(id);
            }
        }
        child = narrow(prune(std::move(child), wanted), wanted);
    }
    return withChildren(std::move(node), std::move(children));
}

LogicalPlanRef prune(LogicalPlanRef node, const ColumnSet& required) {
    switch (node->kind) {
        case LogicalPlanKind::Join:
            return pruneJoin(std::move(node), required);
        case LogicalPlanKind::Filter: {
            ColumnSet need = required;
            collectColumns(*static_cast<LogicalFilter&>(*node).predicate, need);
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return withChild(std::move(node), prune(std::move(child), need));
        }
        case LogicalPlanKind::Project: {
            // What a Project reads is fixed by its expressions, not by its parent.
            ColumnSet need;
            for (const LogicalExprRef& expr : static_cast<LogicalProject&>(*node).expressions) {
                collectColumns(*expr, need);
            }
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return withChild(std::move(node), prune(std::move(child), need));
        }
        case LogicalPlanKind::Sort: {
            ColumnSet need = required;
            for (const LogicalSortKey& key : static_cast<LogicalSort&>(*node).keys) {
                collectColumns(*key.expression, need);
            }
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return withChild(std::move(node), prune(std::move(child), need));
        }
        case LogicalPlanKind::Aggregate: {
            // What an Aggregate reads is fixed by its keys and arguments, not by its
            // parent: its own outputs are computed, whatever the parent asks for. The
            // input is pruned below but not narrowed here, as a Project of just the
            // read columns could have two columns of one name (c.id, o.id).
            auto&     aggregate = static_cast<LogicalAggregate&>(*node);
            ColumnSet need;
            for (const LogicalExprRef& key : aggregate.keys) {
                collectColumns(*key, need);
            }
            for (const LogicalAggregateCall& call : aggregate.aggregates) {
                if (call.arg != nullptr) {
                    collectColumns(*call.arg, need);
                }
            }
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            return withChild(std::move(node), prune(std::move(child), need));
        }
        case LogicalPlanKind::Distinct: {
            // Rows are compared on every column, so none can be dropped below it.
            LogicalPlanRef child = std::move(node->releaseChildren()[0]);
            const ColumnSet all  = outputIds(*child);
            return withChild(std::move(node), prune(std::move(child), all));
        }
        default:
            return node;
    }
}

} // namespace

LogicalPlanRef ProjectionPushdown::apply(LogicalPlanRef plan) const {
    // Only a SELECT is rewritten. Update and Delete need whole rows to address them.
    if (plan->kind != LogicalPlanKind::Project && plan->kind != LogicalPlanKind::Distinct) {
        return plan;
    }
    return prune(std::move(plan), {});
}

} // namespace planner
