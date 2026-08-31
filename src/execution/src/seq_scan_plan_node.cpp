// src/execution/src/seq_scan_plan_node.cpp
#include "execution/plans/seq_scan_plan_node.h"

namespace execution {

using storage::Result;

SeqScanPlanNode::SeqScanPlanNode(TableRef table)
    : AbstractPlanNode(table.schema, {}), table_(std::move(table)) {}

Result<AbstractPlanNode::Ref> SeqScanPlanNode::create(catalog::SystemCatalog& catalog,
                                                      const std::string&      table_name) {
    auto table_result = resolveTable(catalog, table_name);
    if (table_result.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(table_result.error());
    }
    return create(table_result.take());
}

Result<AbstractPlanNode::Ref> SeqScanPlanNode::create(TableRef table) {
    return Result<AbstractPlanNode::Ref>::ok(
        AbstractPlanNode::Ref(new SeqScanPlanNode(std::move(table))));
}

} // namespace execution
