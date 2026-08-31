// src/execution/include/execution/executor_factory.h
#pragma once

#include "execution/execution_context.h"
#include "execution/executors/abstract_executor.h"
#include "execution/plans/abstract_plan_node.h"
#include "storage/common/result.h"

namespace execution {

// Walks a plan tree bottom-up and builds the matching executor tree.
//
// A free function rather than a class: it has no state, and this codebase already
// uses free functions for stateless helpers (see access_method::heap_page).
//
// It returns Result<std::unique_ptr<...>> rather than the repo's usual
// Result<ConcreteType>. A polymorphic type cannot travel by value through
// Result<T> without slicing, and unique_ptr needs no "invalid sentinel" default
// constructor, because Result<T>'s value-initialization of alternative 0 already
// yields nullptr. This is the one place the fallible-construction convention is
// deliberately adapted rather than followed literally.
//
// LIFETIME: `plan` and `context` must outlive the returned executor tree, which
// holds raw pointers into both.
//
// Fails with PlanInvalid on a null plan or a node with the wrong child count.
storage::Result<AbstractExecutor::Ref> buildExecutor(ExecutionContext*       context,
                                                      const AbstractPlanNode* plan);

} // namespace execution
