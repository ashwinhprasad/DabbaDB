// src/execution/include/execution/expressions/abstract_expression.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/common/result.h"

#include <cstdint>
#include <memory>

namespace execution {

// One node of a scalar expression tree, evaluated once per input row.
//
// Every expression knows its result type statically (returnType/returnLength).
// That is what lets ProjectPlanNode build its output Schema without running the
// query, and what lets FilterPlanNode reject a non-boolean predicate when the
// plan is built rather than on the first row.
//
// LIFETIME: children are owned. The whole tree is owned by the plan node holding
// it, and must outlive every executor built from that plan.
class AbstractExpression {
public:
    using Ref = std::unique_ptr<AbstractExpression>;

    virtual ~AbstractExpression() = default;

    AbstractExpression(const AbstractExpression&)            = delete;
    AbstractExpression& operator=(const AbstractExpression&) = delete;

    // Computes this expression's value for `row`, which must conform to
    // `schema`. Fails with InvalidRow if it does not, or TypeMismatch if an
    // operand's runtime type is incompatible with the operator.
    virtual storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const = 0;

    virtual access_method::ColumnType returnType() const = 0;

    // Declared width for CHAR/VARCHAR results; 0 for every other type, matching
    // Column::length's contract.
    virtual uint32_t returnLength() const { return 0; }

    // True if evaluate() is cheap and pure: no IO, no allocation beyond the Value it returns,
    // no subquery or user code, no way to block. Such an expression may run while a page
    // latch is held, which is what lets SeqScan evaluate a pushed-down predicate in place
    // (see TableHeap::scanPage). Defaults to false, so a future node type (subquery, UDF) is
    // never pushed under a latch by accident; it must opt in.
    virtual bool isTrivial() const { return false; }

    // A deep copy. A plan that needs the same expression in two nodes (GroupByPlanNode
    // sorts on the keys it then groups by) clones it rather than sharing ownership.
    virtual Ref clone() const = 0;

protected:
    AbstractExpression() = default;
};

} // namespace execution
