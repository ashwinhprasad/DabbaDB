// src/execution/include/execution/plans/update_plan_node.h
#pragma once

#include "execution/expressions/abstract_expression.h"
#include "execution/plan_common.h"
#include "execution/plans/abstract_plan_node.h"

#include <cstddef>
#include <vector>

namespace execution {

// One `SET column = expression`. Partial updates are the point: the executor
// starts from the child's row and overwrites only the listed columns, so an
// unmentioned column keeps its value without the planner having to synthesize an
// identity expression for it.
struct SetClause {
    std::size_t             column_index;
    AbstractExpression::Ref expression;
};

// Rewrites every row its child produces. Output schema is affectedRowsSchema().
class UpdatePlanNode final : public AbstractPlanNode {
public:
    // `child` must produce rows of the target table WITH their RIDs -- in
    // practice a SeqScan, optionally under a Filter. A Project must not sit
    // between them, because a projected tuple carries no RID; create() enforces
    // that by requiring the child's output schema to match the table's.
    //
    // Fails with PlanInvalid (null child, empty or null-expression clause list,
    // duplicate or out-of-range column_index), InvalidRow (child schema mismatch)
    // and TypeMismatch (a clause's expression is not in the same value category
    // as its target column -- assigning a string to a DOUBLE, say).
    static storage::Result<AbstractPlanNode::Ref>
        create(TableRef table, AbstractPlanNode::Ref child, std::vector<SetClause> set_clauses);

    PlanNodeType type() const override { return PlanNodeType::Update; }

    const TableRef&               table()      const { return table_; }
    const std::vector<SetClause>& setClauses() const { return set_clauses_; }

private:
    UpdatePlanNode(access_method::Schema output_schema, TableRef table,
                   AbstractPlanNode::Ref child, std::vector<SetClause> set_clauses);

    TableRef               table_;
    std::vector<SetClause> set_clauses_;
};

} // namespace execution
