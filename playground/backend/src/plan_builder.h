// playground/backend/src/plan_builder.h
#pragma once

#include "catalog/system_catalog.h"
#include "execution/plans/abstract_plan_node.h"
#include "json_codec.h"

#include <map>
#include <string>
#include <vector>

namespace playground {

// The outcome of decoding a plan DAG from JSON into engine plan nodes.
//
// Wire format:
//   { "nodes": [ { "id": "n1", "type": "SeqScan", "params": { "table": "users" } }, ... ],
//     "edges": [ { "from": "n1", "to": "n2", "slot": 0 }, ... ] }
//
// An edge runs from a child (producer) to its parent (consumer); `slot` is the
// parent's input index -- 0 for everything except NestedLoopJoin, where 0 is the left
// input and 1 the right.
//
// Node types and params:
//   CreateTable     { table, columns: [ {name, type, length} ] }
//   SeqScan         { table }
//   Filter          { predicate }
//   Project         { items: [ {alias, expr} ] }
//   Insert          { table, rows: [ [value...] ] }   -- or one input edge for INSERT..SELECT
//   Update          { table, sets: [ {column, expr} ] }
//   Delete          { table }
//   NestedLoopJoin  { predicate?, blockSize? }
//
// Expressions:
//   {kind:"column", name}   {kind:"const", type, value}
//   {kind:"cmp",   op: EQ|NE|LT|LE|GT|GE, left, right}
//   {kind:"logic", op: AND|OR|NOT,        left, right}   (NOT takes only `left`)
//   {kind:"arith", op: ADD|SUB|MUL|DIV,   left, right}
struct BuildResult {
    // Per node id: its output schema (see schemaToJson), or the error that stopped it.
    std::map<std::string, json>      schemas;
    std::map<std::string, json>      node_errors;
    // Problems with the plan as a whole (cycle, several sinks, ...): code + message.
    std::vector<json>                plan_errors;
    // Set only if every node built and the plan has exactly one sink.
    execution::AbstractPlanNode::Ref root;

    bool ok() const { return root != nullptr; }
};

// Builds every node it can, in dependency order, so that one bad node does not hide
// the schemas of unrelated ones. Never throws for a bad plan; the problems land in
// the result. A malformed document (missing "nodes", wrong JSON types) does throw
// PlanError.
BuildResult buildPlan(const json& document, catalog::SystemCatalog& catalog);

} // namespace playground
