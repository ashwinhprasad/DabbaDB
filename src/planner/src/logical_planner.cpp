// src/planner/src/logical_planner.cpp
#include "planner/logical_planner.h"

#include <utility>

namespace planner {

namespace {

LogicalPlanRef scanOf(BoundTable table) {
    return std::make_unique<LogicalScan>(std::move(table.info), table.relation,
                                         std::move(table.qualifier));
}

LogicalPlanRef withFilter(LogicalPlanRef input, LogicalExprRef predicate) {
    if (predicate == nullptr) {
        return input;
    }
    return std::make_unique<LogicalFilter>(std::move(input), std::move(predicate));
}

LogicalPlanRef planSelect(BoundSelect select) {
    LogicalPlanRef plan = scanOf(std::move(select.from));
    for (BoundJoin& join : select.joins) {
        plan = std::make_unique<LogicalJoin>(join.type, std::move(plan),
                                             scanOf(std::move(join.table)),
                                             std::move(join.condition));
    }
    plan = withFilter(std::move(plan), std::move(select.where));
    if (select.grouped) {
        plan = std::make_unique<LogicalAggregate>(std::move(plan), std::move(select.group_keys),
                                                  std::move(select.aggregates));
        plan = withFilter(std::move(plan), std::move(select.having));
    }

    std::vector<LogicalExprRef> exprs;
    std::vector<std::string>    names;
    exprs.reserve(select.items.size());
    names.reserve(select.items.size());
    for (BoundSelectItem& item : select.items) {
        exprs.push_back(std::move(item.expr));
        names.push_back(std::move(item.name));
    }
    plan = std::make_unique<LogicalProject>(std::move(plan), std::move(exprs), std::move(names));

    if (select.distinct) {
        plan = std::make_unique<LogicalDistinct>(std::move(plan));
    }
    return plan;
}

struct Planner {
    LogicalPlanRef operator()(BoundSelect&& s) const { return planSelect(std::move(s)); }

    LogicalPlanRef operator()(BoundInsert&& s) const {
        return std::make_unique<LogicalInsert>(std::move(s.table), std::move(s.rows));
    }

    LogicalPlanRef operator()(BoundUpdate&& s) const {
        catalog::TableInfo info = s.table.info;
        LogicalPlanRef     child = withFilter(scanOf(std::move(s.table)), std::move(s.where));
        return std::make_unique<LogicalUpdate>(std::move(info), std::move(child),
                                               std::move(s.assignments));
    }

    LogicalPlanRef operator()(BoundDelete&& s) const {
        catalog::TableInfo info  = s.table.info;
        LogicalPlanRef     child = withFilter(scanOf(std::move(s.table)), std::move(s.where));
        return std::make_unique<LogicalDelete>(std::move(info), std::move(child));
    }

    LogicalPlanRef operator()(BoundCreateTable&& s) const {
        return std::make_unique<LogicalCreateTable>(std::move(s.table), std::move(s.columns),
                                                    s.if_not_exists, s.already_exists);
    }

    LogicalPlanRef operator()(BoundDropTable&& s) const {
        return std::make_unique<LogicalDropTable>(std::move(s.table), std::move(s.info),
                                                  s.if_exists);
    }
};

} // namespace

LogicalPlanRef planLogical(BoundStatement bound) {
    return std::visit(Planner{}, std::move(bound));
}

PlanResult<LogicalPlanRef> planStatement(const parser::Statement& statement,
                                         CatalogReader&           catalog) {
    Binder binder(catalog);
    auto   bound = binder.bind(statement);
    if (bound.isErr()) {
        return bound.error();
    }
    return planLogical(bound.take());
}

} // namespace planner
