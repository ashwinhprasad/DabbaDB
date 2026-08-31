// src/execution/src/update_plan_node.cpp
#include "execution/plans/update_plan_node.h"

#include "execution/value_compare.h"

#include <unordered_set>

namespace execution {

using access_method::Schema;
using storage::Error;
using storage::Result;

UpdatePlanNode::UpdatePlanNode(Schema output_schema, TableRef table, AbstractPlanNode::Ref child,
                               std::vector<SetClause> set_clauses)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      table_(std::move(table)), set_clauses_(std::move(set_clauses)) {}

Result<AbstractPlanNode::Ref> UpdatePlanNode::create(TableRef table, AbstractPlanNode::Ref child,
                                                     std::vector<SetClause> set_clauses) {
    if (child == nullptr) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("An UPDATE needs a child plan node to supply rows and RIDs"));
    }
    if (set_clauses.empty()) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("An UPDATE needs at least one SET clause"));
    }
    if (!schemasMatch(child->outputSchema(), table.schema)) {
        return Result<AbstractPlanNode::Ref>::err(Error::invalidRow(
            "An UPDATE's child must produce whole rows of table '" + table.table_name
            + "'; a projection cannot sit between them, because it carries no RID"));
    }

    std::unordered_set<std::size_t> seen_columns;
    for (const auto& clause : set_clauses) {
        if (clause.expression == nullptr) {
            return Result<AbstractPlanNode::Ref>::err(
                Error::planInvalid("A SET clause has a null expression"));
        }
        if (clause.column_index >= table.schema.columnCount()) {
            return Result<AbstractPlanNode::Ref>::err(Error::planInvalid(
                "SET column index " + std::to_string(clause.column_index)
                + " is out of range for table '" + table.table_name + "'"));
        }
        if (!seen_columns.insert(clause.column_index).second) {
            return Result<AbstractPlanNode::Ref>::err(Error::planInvalid(
                "Column '" + table.schema.columns()[clause.column_index].name
                + "' is assigned twice in the same UPDATE"));
        }

        // Category rather than exact type: assigning an INT32 literal to a DOUBLE
        // column is fine and UpdateExecutor widens it with coerceTo(). Assigning
        // a string to a DOUBLE never is.
        const access_method::ColumnType target = table.schema.columns()[clause.column_index].type;
        if (categoryOf(clause.expression->returnType()) != categoryOf(target)) {
            return Result<AbstractPlanNode::Ref>::err(Error::typeMismatch(
                "Cannot assign a " + typeNameOf(clause.expression->returnType()) + " value to "
                + typeNameOf(target) + " column '"
                + table.schema.columns()[clause.column_index].name + "'"));
        }
    }

    auto schema_result = affectedRowsSchema();
    if (schema_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(schema_result.error());
    }
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new UpdatePlanNode(
        schema_result.take(), std::move(table), std::move(child), std::move(set_clauses))));
}

} // namespace execution
