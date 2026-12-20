// src/planner/src/plan_rewrite.cpp
#include "plan_rewrite.h"

#include <cassert>
#include <string>
#include <utility>

namespace planner {

LogicalPlanRef withChildren(LogicalPlanRef node, std::vector<LogicalPlanRef> children) {
    switch (node->kind) {
        case LogicalPlanKind::Scan:
        case LogicalPlanKind::Insert:
        case LogicalPlanKind::CreateTable:
        case LogicalPlanKind::DropTable:
            assert(children.empty());
            return node;
        case LogicalPlanKind::Filter: {
            assert(children.size() == 1);
            auto& filter = static_cast<LogicalFilter&>(*node);
            return std::make_unique<LogicalFilter>(std::move(children[0]),
                                                   std::move(filter.predicate));
        }
        case LogicalPlanKind::Project: {
            assert(children.size() == 1);
            auto&                    project = static_cast<LogicalProject&>(*node);
            std::vector<std::string> names;
            names.reserve(project.expressions.size());
            for (const LogicalColumn& column : project.output()) {
                names.push_back(column.name);
            }
            return std::make_unique<LogicalProject>(std::move(children[0]),
                                                    std::move(project.expressions),
                                                    std::move(names));
        }
        case LogicalPlanKind::Join: {
            assert(children.size() == 2);
            auto& join = static_cast<LogicalJoin&>(*node);
            return std::make_unique<LogicalJoin>(join.type, std::move(children[0]),
                                                 std::move(children[1]),
                                                 std::move(join.condition));
        }
        case LogicalPlanKind::Distinct:
            assert(children.size() == 1);
            return std::make_unique<LogicalDistinct>(std::move(children[0]));
        case LogicalPlanKind::Sort: {
            assert(children.size() == 1);
            auto& sort = static_cast<LogicalSort&>(*node);
            return std::make_unique<LogicalSort>(std::move(children[0]), std::move(sort.keys));
        }
        case LogicalPlanKind::Aggregate: {
            assert(children.size() == 1);
            auto& aggregate = static_cast<LogicalAggregate&>(*node);
            return std::make_unique<LogicalAggregate>(std::move(children[0]),
                                                      std::move(aggregate.keys),
                                                      std::move(aggregate.aggregates));
        }
        case LogicalPlanKind::Update: {
            assert(children.size() == 1);
            auto& update = static_cast<LogicalUpdate&>(*node);
            return std::make_unique<LogicalUpdate>(std::move(update.table),
                                                   std::move(children[0]),
                                                   std::move(update.assignments));
        }
        case LogicalPlanKind::Delete: {
            assert(children.size() == 1);
            auto& del = static_cast<LogicalDelete&>(*node);
            return std::make_unique<LogicalDelete>(std::move(del.table), std::move(children[0]));
        }
    }
    return node;
}

LogicalPlanRef withChild(LogicalPlanRef node, LogicalPlanRef child) {
    std::vector<LogicalPlanRef> children;
    children.push_back(std::move(child));
    return withChildren(std::move(node), std::move(children));
}

std::set<ColumnId> outputIds(const LogicalPlan& plan) {
    std::set<ColumnId> ids;
    for (const LogicalColumn& column : plan.output()) {
        if (column.source.has_value()) {
            ids.insert(*column.source);
        }
    }
    return ids;
}

bool coveredBy(const std::set<ColumnId>& ids, const std::set<ColumnId>& available) {
    for (const ColumnId& id : ids) {
        if (available.count(id) == 0) {
            return false;
        }
    }
    return true;
}

} // namespace planner
