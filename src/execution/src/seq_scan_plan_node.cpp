// src/execution/src/seq_scan_plan_node.cpp
#include "execution/plans/seq_scan_plan_node.h"

#include "execution/value_compare.h"

namespace execution {

using access_method::ColumnType;
using storage::Error;
using storage::Result;

SeqScanPlanNode::SeqScanPlanNode(TableRef table, AbstractExpression::Ref predicate,
                                 transaction::LockMode row_lock_mode)
    : AbstractPlanNode(table.schema, {}), table_(std::move(table)),
      predicate_(std::move(predicate)), row_lock_mode_(row_lock_mode) {}

Result<AbstractPlanNode::Ref> SeqScanPlanNode::create(catalog::SystemCatalog& catalog,
                                                      const std::string&      table_name,
                                                      AbstractExpression::Ref predicate,
                                                      transaction::LockMode   row_lock_mode) {
    auto table_result = resolveTable(catalog, table_name);
    if (table_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(table_result.error());
    }
    return create(table_result.take(), std::move(predicate), row_lock_mode);
}

Result<AbstractPlanNode::Ref> SeqScanPlanNode::create(TableRef table,
                                                      AbstractExpression::Ref predicate,
                                                      transaction::LockMode   row_lock_mode) {
    if (row_lock_mode != transaction::LockMode::S && row_lock_mode != transaction::LockMode::X) {
        return Result<AbstractPlanNode::Ref>::err(
            Error::planInvalid("A scan's row lock mode must be S or X"));
    }
    if (predicate != nullptr && predicate->returnType() != ColumnType::BOOLEAN) {
        return Result<AbstractPlanNode::Ref>::err(Error::typeMismatch(
            "A scan predicate must be BOOLEAN, not " + typeNameOf(predicate->returnType())));
    }
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(
        new SeqScanPlanNode(std::move(table), std::move(predicate), row_lock_mode)));
}

} // namespace execution
