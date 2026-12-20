// src/execution/src/sort_plan_node.cpp
#include "execution/plans/sort_plan_node.h"

namespace execution {

using access_method::Schema;
using storage::Error;
using storage::Result;

SortPlanNode::SortPlanNode(Schema output_schema, AbstractPlanNode::Ref child,
                           std::vector<SortKey> keys, std::size_t run_size,
                           std::size_t merge_fan_in)
    : AbstractPlanNode(std::move(output_schema), makeChildren(std::move(child))),
      keys_(std::move(keys)), run_size_(run_size), merge_fan_in_(merge_fan_in) {}

Result<AbstractPlanNode::Ref> SortPlanNode::create(AbstractPlanNode::Ref child,
                                                   std::vector<SortKey> keys,
                                                   std::size_t run_size,
                                                   std::size_t merge_fan_in) {
    using Out = Result<AbstractPlanNode::Ref>;
    if (child == nullptr) {
        return Out::err(Error::planInvalid("A sort needs a child plan node"));
    }
    if (keys.empty()) {
        return Out::err(Error::planInvalid("A sort needs at least one sort key"));
    }
    for (const SortKey& key : keys) {
        if (key.expression == nullptr) {
            return Out::err(Error::planInvalid("A sort key needs an expression"));
        }
    }
    if (run_size < 1) {
        return Out::err(Error::planInvalid("A sort's run size must be at least 1"));
    }
    if (merge_fan_in < 2) {
        return Out::err(Error::planInvalid("A sort's merge fan-in must be at least 2"));
    }

    Schema output_schema = child->outputSchema();
    return Out::ok(AbstractPlanNode::Ref(new SortPlanNode(
        std::move(output_schema), std::move(child), std::move(keys), run_size, merge_fan_in)));
}

} // namespace execution
