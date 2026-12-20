// src/execution/src/group_by_plan_node.cpp
#include "execution/plans/group_by_plan_node.h"

#include "access_method/schema/column.h"
#include "execution/value_compare.h"

namespace execution {

using access_method::Column;
using access_method::ColumnType;
using access_method::Schema;
using storage::Error;
using storage::Result;

namespace {

const char* kindName(AggregateKind kind) {
    switch (kind) {
        case AggregateKind::CountStar: return "COUNT(*)";
        case AggregateKind::Count:     return "COUNT";
        case AggregateKind::Sum:       return "SUM";
        case AggregateKind::Min:       return "MIN";
        case AggregateKind::Max:       return "MAX";
        case AggregateKind::Avg:       return "AVG";
    }
    return "?";
}

} // namespace

GroupByPlanNode::GroupByPlanNode(Schema output_schema, AbstractPlanNode::Ref child,
                                 std::vector<GroupKey> keys, std::vector<AggregateSpec> aggregates)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      keys_(std::move(keys)), aggregates_(std::move(aggregates)) {}

Result<AbstractPlanNode::Ref> GroupByPlanNode::create(AbstractPlanNode::Ref child,
                                                      std::vector<GroupKey> keys,
                                                      std::vector<AggregateSpec> aggregates,
                                                      std::size_t run_size,
                                                      std::size_t merge_fan_in) {
    using Out = Result<AbstractPlanNode::Ref>;
    if (child == nullptr) {
        return Out::err(Error::planInvalid("A group-by needs a child plan node"));
    }
    if (keys.empty() && aggregates.empty()) {
        return Out::err(Error::planInvalid("A group-by needs at least one key or aggregate"));
    }
    if (run_size < 1) {
        return Out::err(Error::planInvalid("A group-by's run size must be at least 1"));
    }
    if (merge_fan_in < 2) {
        return Out::err(Error::planInvalid("A group-by's merge fan-in must be at least 2"));
    }

    std::vector<Column> columns;
    columns.reserve(keys.size() + aggregates.size());

    for (const GroupKey& key : keys) {
        if (key.expression == nullptr) {
            return Out::err(Error::planInvalid("A group-by key needs an expression"));
        }
        columns.push_back(
            Column{key.name, key.expression->returnType(), key.expression->returnLength()});
    }

    for (const AggregateSpec& aggregate : aggregates) {
        const std::string name = kindName(aggregate.kind);
        if (aggregate.kind == AggregateKind::CountStar) {
            if (aggregate.argument != nullptr) {
                return Out::err(Error::planInvalid("COUNT(*) takes no argument"));
            }
            columns.push_back(Column{aggregate.name, ColumnType::INT64, 0});
            continue;
        }
        if (aggregate.argument == nullptr) {
            return Out::err(Error::planInvalid(name + " needs an argument"));
        }
        const ColumnType arg_type = aggregate.argument->returnType();

        switch (aggregate.kind) {
            case AggregateKind::Count:
                columns.push_back(Column{aggregate.name, ColumnType::INT64, 0});
                break;
            case AggregateKind::Sum:
            case AggregateKind::Avg: {
                if (categoryOf(arg_type) != ValueCategory::Numeric) {
                    return Out::err(Error::typeMismatch(
                        name + " needs a numeric argument, not " + typeNameOf(arg_type)));
                }
                const ColumnType result = aggregate.kind == AggregateKind::Avg
                                              || arg_type == ColumnType::DOUBLE
                                              ? ColumnType::DOUBLE : ColumnType::INT64;
                columns.push_back(Column{aggregate.name, result, 0});
                break;
            }
            default: // Min, Max
                columns.push_back(
                    Column{aggregate.name, arg_type, aggregate.argument->returnLength()});
                break;
        }
    }

    auto schema = Schema::create(std::move(columns));
    if (schema.isErr()) {
        return Out::err(schema.error());
    }

    if (!keys.empty()) {
        std::vector<SortKey> sort_keys;
        sort_keys.reserve(keys.size());
        for (const GroupKey& key : keys) {
            sort_keys.push_back(SortKey{key.expression->clone(), true});
        }
        auto sorted = SortPlanNode::create(std::move(child), std::move(sort_keys), run_size,
                                           merge_fan_in);
        if (sorted.isErr()) {
            return sorted;
        }
        child = sorted.take();
    }

    return Out::ok(AbstractPlanNode::Ref(new GroupByPlanNode(
        schema.take(), std::move(child), std::move(keys), std::move(aggregates))));
}

} // namespace execution
