// src/execution/src/executor_factory.cpp
#include "execution/executor_factory.h"

#include "execution/executors/create_table_executor.h"
#include "execution/executors/delete_executor.h"
#include "execution/executors/filter_executor.h"
#include "execution/executors/group_by_executor.h"
#include "execution/executors/insert_executor.h"
#include "execution/executors/nested_loop_join_executor.h"
#include "execution/executors/project_executor.h"
#include "execution/executors/seq_scan_executor.h"
#include "execution/executors/sort_executor.h"
#include "execution/executors/update_executor.h"
#include "execution/plans/create_table_plan_node.h"
#include "execution/plans/delete_plan_node.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/group_by_plan_node.h"
#include "execution/plans/insert_plan_node.h"
#include "execution/plans/nested_loop_join_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "execution/plans/sort_plan_node.h"
#include "execution/plans/update_plan_node.h"

#include <string>

namespace execution {

using storage::Error;
using storage::Result;

namespace {

// Builds the single child of a one-child node. The plan nodes' create() factories
// already reject a null child, so a wrong child count here means a plan node was
// constructed some other way.
Result<AbstractExecutor::Ref> buildOnlyChild(ExecutionContext*       context,
                                             const AbstractPlanNode* plan,
                                             const std::string&      node_name) {
    if (plan->childCount() != 1) {
        return Result<AbstractExecutor::Ref>::err(Error::planInvalid(
            node_name + " needs exactly one child, but has "
            + std::to_string(plan->childCount())));
    }
    return buildExecutor(context, plan->childAt(0));
}

} // namespace

Result<AbstractExecutor::Ref> buildExecutor(ExecutionContext*       context,
                                            const AbstractPlanNode* plan) {
    if (context == nullptr || plan == nullptr) {
        return Result<AbstractExecutor::Ref>::err(
            Error::planInvalid("buildExecutor() needs a non-null plan and context"));
    }

    switch (plan->type()) {
        case PlanNodeType::SeqScan: {
            const auto* node = static_cast<const SeqScanPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new SeqScanExecutor(context, node)));
        }

        case PlanNodeType::Filter: {
            auto child = buildOnlyChild(context, plan, "A filter");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const FilterPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new FilterExecutor(context, node, child.take())));
        }

        case PlanNodeType::Project: {
            auto child = buildOnlyChild(context, plan, "A projection");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const ProjectPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new ProjectExecutor(context, node, child.take())));
        }

        case PlanNodeType::Insert: {
            const auto* node = static_cast<const InsertPlanNode*>(plan);
            AbstractExecutor::Ref child;   // stays null for INSERT ... VALUES
            if (node->hasChild()) {
                auto child_result = buildOnlyChild(context, plan, "An INSERT ... SELECT");
                if (child_result.isErr()) { return child_result; }
                child = child_result.take();
            }
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new InsertExecutor(context, node, std::move(child))));
        }

        case PlanNodeType::Update: {
            auto child = buildOnlyChild(context, plan, "An UPDATE");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const UpdatePlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new UpdateExecutor(context, node, child.take())));
        }

        case PlanNodeType::Delete: {
            auto child = buildOnlyChild(context, plan, "A DELETE");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const DeletePlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new DeleteExecutor(context, node, child.take())));
        }

        case PlanNodeType::CreateTable: {
            const auto* node = static_cast<const CreateTablePlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new CreateTableExecutor(context, node)));
        }

        case PlanNodeType::Sort: {
            auto child = buildOnlyChild(context, plan, "A sort");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const SortPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new SortExecutor(context, node, child.take())));
        }

        case PlanNodeType::GroupBy: {
            auto child = buildOnlyChild(context, plan, "A group-by");
            if (child.isErr()) { return child; }
            const auto* node = static_cast<const GroupByPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(
                AbstractExecutor::Ref(new GroupByExecutor(context, node, child.take())));
        }

        case PlanNodeType::NestedLoopJoin: {
            if (plan->childCount() != 2) {
                return Result<AbstractExecutor::Ref>::err(Error::planInvalid(
                    "A join needs exactly two children, but has "
                    + std::to_string(plan->childCount())));
            }
            auto left = buildExecutor(context, plan->childAt(0));
            if (left.isErr()) { return left; }
            auto right = buildExecutor(context, plan->childAt(1));
            if (right.isErr()) { return right; }
            const auto* node = static_cast<const NestedLoopJoinPlanNode*>(plan);
            return Result<AbstractExecutor::Ref>::ok(AbstractExecutor::Ref(
                new NestedLoopJoinExecutor(context, node, left.take(), right.take())));
        }
    }

    return Result<AbstractExecutor::Ref>::err(Error::planInvalid("Unhandled plan node type"));
}

} // namespace execution
