// src/execution/include/execution/plans/abstract_plan_node.h
#pragma once

#include "access_method/schema/schema.h"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace execution {

// A tag rather than RTTI: buildExecutor() switches on this and static_casts.
// dynamic_cast would work too, but a closed set of node types is exactly what an
// enum is for, and the switch makes a forgotten node type a compiler warning.
enum class PlanNodeType { SeqScan, Filter, Project, Insert, Update, Delete, NestedLoopJoin, CreateTable, Sort, GroupBy };

// One node of a physical plan: an immutable, re-executable description of one
// query step. An executor, by contrast, holds a cursor and a page of state; the
// separation is what makes init()-rewind and future plan rewriting possible.
//
// A plan node OWNS its output Schema, computed and validated by its create()
// factory. That is this module's answer to "Schema::create is fallible but a
// constructor cannot fail": all fallible Schema construction happens in the
// planner, where the repo's Result-returning-factory pattern fits a value type
// perfectly, and executors then borrow `const Schema&` for free. It also lets a
// caller inspect a query's result shape before running it.
//
// LIFETIME: the plan tree must outlive the executor tree built from it, because
// executors hold raw pointers into it -- plan nodes and expression trees alike.
class AbstractPlanNode {
public:
    using Ref = std::unique_ptr<AbstractPlanNode>;

    virtual ~AbstractPlanNode() = default;

    AbstractPlanNode(const AbstractPlanNode&)            = delete;
    AbstractPlanNode& operator=(const AbstractPlanNode&) = delete;

    virtual PlanNodeType type() const = 0;

    const access_method::Schema& outputSchema() const { return output_schema_; }

    std::size_t childCount() const { return children_.size(); }

    // Precondition: index < childCount().
    const AbstractPlanNode* childAt(std::size_t index) const { return children_[index].get(); }

protected:
    AbstractPlanNode(access_method::Schema output_schema, std::vector<Ref> children)
        : output_schema_(std::move(output_schema)), children_(std::move(children)) {}

    // std::vector's initializer_list constructor copies, which a vector of
    // move-only Refs cannot do, so single-child nodes go through this instead of
    // writing `{std::move(child)}` at each call site.
    static std::vector<Ref> makeChildren(Ref child) {
        std::vector<Ref> children;
        if (child != nullptr) {
            children.push_back(std::move(child));
        }
        return children;
    }

    // The two-child equivalent, for joins: index 0 is left, index 1 is right.
    static std::vector<Ref> makeChildren(Ref left, Ref right) {
        std::vector<Ref> children;
        children.push_back(std::move(left));
        children.push_back(std::move(right));
        return children;
    }

private:
    // A vector rather than a single child_, even though no node here has more
    // than one: it is the shape a join needs, and it lets buildExecutor() recurse
    // without knowing any node's arity.
    access_method::Schema output_schema_;
    std::vector<Ref>      children_;
};

} // namespace execution
