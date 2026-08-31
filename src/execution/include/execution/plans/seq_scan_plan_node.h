// src/execution/include/execution/plans/seq_scan_plan_node.h
#pragma once

#include "execution/plan_common.h"
#include "execution/plans/abstract_plan_node.h"

#include <string>

namespace execution {

// A full scan of one table, the only leaf node in this module.
//
// Its output schema is the table's own schema as recorded in the catalog;
// SeqScanExecutor::init() cross-checks that against the copy stored on the
// TableHeap's header page and fails with CatalogCorrupted if the two disagree.
class SeqScanPlanNode final : public AbstractPlanNode {
public:
    // Fails with TableNotFound or SchemaInvalid, via resolveTable().
    static storage::Result<AbstractPlanNode::Ref>
        create(catalog::SystemCatalog& catalog, const std::string& table_name);

    // For a caller that has already resolved the table (an Update or Delete
    // planner, which needs the same TableRef for its own node).
    static storage::Result<AbstractPlanNode::Ref> create(TableRef table);

    PlanNodeType    type()  const override { return PlanNodeType::SeqScan; }
    const TableRef& table() const { return table_; }

private:
    explicit SeqScanPlanNode(TableRef table);

    TableRef table_;
};

} // namespace execution
