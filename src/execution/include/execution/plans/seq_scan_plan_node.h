// src/execution/include/execution/plans/seq_scan_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plan_common.h"
#include "execution/plans/abstract_plan_node.h"
#include "transaction/lock_manager.h"

#include <string>

namespace execution {

// A full scan of one table, the only leaf node in this module.
//
// OPTIONAL PREDICATE. A scan may carry a filter predicate over the table's own columns. The
// scan then emits only rows for which it is true, and -- when it runs under a transaction --
// takes a commit-duration row lock (rowLockMode()) only on those rows; non-matching rows are
// never locked long term. Evaluating the predicate is itself a read, so the scan never acts on
// a value written by another uncommitted transaction: see TableHeap::scanPage for the
// algorithm and the isolation tradeoffs.
//
// rowLockMode() is S for a read. An UPDATE/DELETE planner asks for X so the scan locks the
// rows it will write directly, instead of S now and an upgrade later (a deadlock-prone
// pattern).
//
// Its output schema is the table's own schema as recorded in the catalog;
// SeqScanExecutor::init() cross-checks that against the copy stored on the
// TableHeap's header page and fails with CatalogCorrupted if the two disagree.
class SeqScanPlanNode final : public AbstractPlanNode {
public:
    // Fails with TableNotFound or SchemaInvalid, via resolveTable(), and with whatever
    // create(TableRef, ...) rejects.
    static storage::Result<AbstractPlanNode::Ref>
        create(catalog::SystemCatalog& catalog, const std::string& table_name,
               AbstractExpression::Ref predicate = nullptr,
               transaction::LockMode   row_lock_mode = transaction::LockMode::S);

    // For a caller that has already resolved the table (an Update or Delete
    // planner, which needs the same TableRef for its own node).
    //
    // `predicate` may be null (no filtering). It is evaluated against the table's schema and
    // must be BOOLEAN, else TypeMismatch. `row_lock_mode` must be S or X, else PlanInvalid.
    static storage::Result<AbstractPlanNode::Ref>
        create(TableRef table, AbstractExpression::Ref predicate = nullptr,
               transaction::LockMode row_lock_mode = transaction::LockMode::S);

    PlanNodeType    type()  const override { return PlanNodeType::SeqScan; }
    const TableRef& table() const { return table_; }

    // Null if the scan is unfiltered.
    const AbstractExpression* predicate()   const { return predicate_.get(); }
    transaction::LockMode     rowLockMode() const { return row_lock_mode_; }

private:
    SeqScanPlanNode(TableRef table, AbstractExpression::Ref predicate,
                    transaction::LockMode row_lock_mode);

    TableRef                table_;
    AbstractExpression::Ref predicate_;
    transaction::LockMode   row_lock_mode_;
};

} // namespace execution
