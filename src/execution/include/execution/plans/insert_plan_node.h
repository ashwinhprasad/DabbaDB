// src/execution/include/execution/plans/insert_plan_node.h
#pragma once

#include "access_method/schema/row.h"
#include "execution/plan_common.h"
#include "execution/plans/abstract_plan_node.h"

#include <vector>

namespace execution {

// Appends rows to a table. They come either from a literal list
// (INSERT ... VALUES) or from a child executor (INSERT ... SELECT), never both.
//
// Its output schema is affectedRowsSchema(): one INT64 column named
// "affected_rows", holding a single row. Keeping DML inside the ordinary next()
// contract is what lets ExecutionEngine::execute() run a SELECT and an INSERT
// through the same code path.
class InsertPlanNode final : public AbstractPlanNode {
public:
    // INSERT ... VALUES. Fails with PlanInvalid if `rows` is empty.
    static storage::Result<AbstractPlanNode::Ref>
        create(TableRef table, std::vector<access_method::Row> rows);

    // INSERT ... SELECT. Fails with PlanInvalid if child is null, and with
    // InvalidRow if the child's output schema does not match the target table's,
    // so a shape error surfaces before a single row has been written.
    static storage::Result<AbstractPlanNode::Ref>
        create(TableRef table, AbstractPlanNode::Ref child);

    PlanNodeType type() const override { return PlanNodeType::Insert; }

    const TableRef&                        table() const { return table_; }
    const std::vector<access_method::Row>& rows()  const { return rows_; }
    bool hasChild() const { return childCount() == 1; }

private:
    InsertPlanNode(access_method::Schema output_schema, TableRef table,
                   AbstractPlanNode::Ref child, std::vector<access_method::Row> rows);

    TableRef                        table_;
    std::vector<access_method::Row> rows_; // empty when hasChild()
};

} // namespace execution
