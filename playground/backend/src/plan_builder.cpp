// playground/backend/src/plan_builder.cpp
#include "plan_builder.h"

#include "access_method/schema/column.h"
#include "execution/expressions/arithmetic_expression.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/expressions/logic_expression.h"
#include "execution/plan_common.h"
#include "execution/plans/create_table_plan_node.h"
#include "execution/plans/delete_plan_node.h"
#include "execution/plans/filter_plan_node.h"
#include "execution/plans/insert_plan_node.h"
#include "execution/plans/nested_loop_join_plan_node.h"
#include "execution/plans/project_plan_node.h"
#include "execution/plans/seq_scan_plan_node.h"
#include "execution/plans/update_plan_node.h"

#include <deque>
#include <set>

namespace playground {

using namespace execution;
using access_method::Column;
using access_method::ColumnType;
using access_method::Row;
using access_method::Schema;
using access_method::Value;

namespace {

constexpr int MAX_EXPRESSION_DEPTH = 64;

// ─── JSON access helpers ─────────────────────────────────────────────────────

const json& field(const json& object, const char* key, const std::string& node_id,
                  const std::string& context) {
    if (!object.is_object() || !object.contains(key)) {
        throw PlanError("PlanInvalid", context + " is missing '" + key + "'", node_id);
    }
    return object.at(key);
}

std::string stringField(const json& object, const char* key, const std::string& node_id,
                        const std::string& context) {
    const json& value = field(object, key, node_id, context);
    if (!value.is_string()) {
        throw PlanError("PlanInvalid", context + ": '" + key + "' must be a string", node_id);
    }
    return value.get<std::string>();
}

const json& arrayField(const json& object, const char* key, const std::string& node_id,
                       const std::string& context) {
    const json& value = field(object, key, node_id, context);
    if (!value.is_array()) {
        throw PlanError("PlanInvalid", context + ": '" + key + "' must be an array", node_id);
    }
    return value;
}

// ─── expressions ─────────────────────────────────────────────────────────────

AbstractExpression::Ref buildExpression(const json& spec, const Schema& schema,
                                        const std::string& node_id, int depth = 0) {
    if (depth > MAX_EXPRESSION_DEPTH) {
        throw PlanError("PlanInvalid", "Expression is nested too deeply", node_id);
    }
    const std::string kind = stringField(spec, "kind", node_id, "Expression");

    if (kind == "column") {
        const std::string name = stringField(spec, "name", node_id, "Column expression");
        return unwrap(ColumnValueExpression::create(schema, name), node_id);
    }

    if (kind == "const") {
        const std::string type_name = stringField(spec, "type", node_id, "Constant");
        ColumnType        type      = parseColumnType(type_name, node_id);
        if (type == ColumnType::CHAR) {
            type = ColumnType::VARCHAR; // string literals type as VARCHAR (expressions.md)
        }
        return ConstantExpression::create(
            decodeValue(field(spec, "value", node_id, "Constant"), type, node_id, "Constant value"));
    }

    auto operand = [&](const char* key) {
        return buildExpression(field(spec, key, node_id, "'" + kind + "' expression"), schema,
                               node_id, depth + 1);
    };

    if (kind == "cmp") {
        const std::string op = stringField(spec, "op", node_id, "Comparison");
        ComparisonType    type;
        if      (op == "EQ") type = ComparisonType::EQ;
        else if (op == "NE") type = ComparisonType::NE;
        else if (op == "LT") type = ComparisonType::LT;
        else if (op == "LE") type = ComparisonType::LE;
        else if (op == "GT") type = ComparisonType::GT;
        else if (op == "GE") type = ComparisonType::GE;
        else throw PlanError("PlanInvalid", "Unknown comparison operator '" + op + "'", node_id);
        auto left  = operand("left");
        auto right = operand("right");
        return unwrap(ComparisonExpression::create(type, std::move(left), std::move(right)),
                      node_id);
    }

    if (kind == "logic") {
        const std::string op = stringField(spec, "op", node_id, "Logic expression");
        LogicType         type;
        if      (op == "AND") type = LogicType::AND;
        else if (op == "OR")  type = LogicType::OR;
        else if (op == "NOT") type = LogicType::NOT;
        else throw PlanError("PlanInvalid", "Unknown logic operator '" + op + "'", node_id);
        auto left  = operand("left");
        auto right = type == LogicType::NOT ? AbstractExpression::Ref{} : operand("right");
        return unwrap(LogicExpression::create(type, std::move(left), std::move(right)), node_id);
    }

    if (kind == "arith") {
        const std::string op = stringField(spec, "op", node_id, "Arithmetic expression");
        ArithmeticType    type;
        if      (op == "ADD") type = ArithmeticType::ADD;
        else if (op == "SUB") type = ArithmeticType::SUB;
        else if (op == "MUL") type = ArithmeticType::MUL;
        else if (op == "DIV") type = ArithmeticType::DIV;
        else throw PlanError("PlanInvalid", "Unknown arithmetic operator '" + op + "'", node_id);
        auto left  = operand("left");
        auto right = operand("right");
        return unwrap(ArithmeticExpression::create(type, std::move(left), std::move(right)),
                      node_id);
    }

    throw PlanError("PlanInvalid", "Unknown expression kind '" + kind + "'", node_id);
}

// ─── nodes ───────────────────────────────────────────────────────────────────

struct NodeSpec {
    std::string      id;
    std::string      type;
    json             params = json::object();
    std::vector<AbstractPlanNode::Ref> inputs; // filled by slot, in dependency order
};

std::size_t expectedInputs(const std::string& type, const std::string& node_id,
                           std::size_t* min_inputs) {
    *min_inputs = 1;
    if (type == "CreateTable" || type == "SeqScan") { *min_inputs = 0; return 0; }
    if (type == "Insert")                           { *min_inputs = 0; return 1; }
    if (type == "NestedLoopJoin")                   { *min_inputs = 2; return 2; }
    if (type == "Filter" || type == "Project" || type == "Update" || type == "Delete") {
        return 1;
    }
    throw PlanError("PlanInvalid", "Unknown node type '" + type + "'", node_id);
}

AbstractPlanNode::Ref buildNode(NodeSpec& node, catalog::SystemCatalog& catalog) {
    const std::string& id     = node.id;
    const json&        params = node.params;
    const std::string& type   = node.type;

    auto input = [&](std::size_t slot) -> AbstractPlanNode::Ref {
        return std::move(node.inputs[slot]);
    };
    auto tableOf = [&]() {
        return unwrap(resolveTable(catalog, stringField(params, "table", id, type)), id);
    };

    if (type == "CreateTable") {
        std::vector<Column> columns;
        for (const json& column : arrayField(params, "columns", id, type)) {
            const std::string type_name = stringField(column, "type", id, "Column");
            const ColumnType  col_type  = parseColumnType(type_name, id);
            uint32_t          length    = 0;
            if (column.contains("length") && !column.at("length").is_null()) {
                const Value parsed =
                    decodeValue(column.at("length"), ColumnType::INT32, id, "Column length");
                const int32_t n = std::get<int32_t>(parsed);
                if (n < 0) {
                    throw PlanError("SchemaInvalid", "Column length cannot be negative", id);
                }
                length = static_cast<uint32_t>(n);
            }
            // Length is only meaningful for strings; Schema::create rejects it elsewhere,
            // so drop a stray value the UI may have left behind after a type change.
            if (col_type != ColumnType::CHAR && col_type != ColumnType::VARCHAR) {
                length = 0;
            }
            columns.push_back(Column{stringField(column, "name", id, "Column"), col_type, length});
        }
        return unwrap(CreateTablePlanNode::create(stringField(params, "table", id, type),
                                                  std::move(columns)),
                      id);
    }

    if (type == "SeqScan") {
        return unwrap(SeqScanPlanNode::create(tableOf()), id);
    }

    if (type == "Filter") {
        auto child = input(0);
        auto predicate = buildExpression(field(params, "predicate", id, type),
                                         child->outputSchema(), id);
        return unwrap(FilterPlanNode::create(std::move(child), std::move(predicate)), id);
    }

    if (type == "Project") {
        auto                                 child = input(0);
        std::vector<AbstractExpression::Ref> expressions;
        std::vector<std::string>             aliases;
        for (const json& item : arrayField(params, "items", id, type)) {
            aliases.push_back(stringField(item, "alias", id, "Projection item"));
            expressions.push_back(buildExpression(field(item, "expr", id, "Projection item"),
                                                  child->outputSchema(), id));
        }
        return unwrap(ProjectPlanNode::create(std::move(child), std::move(expressions),
                                              std::move(aliases)),
                      id);
    }

    if (type == "Insert") {
        TableRef table = tableOf();
        if (!node.inputs.empty() && node.inputs[0] != nullptr) {
            return unwrap(InsertPlanNode::create(std::move(table), input(0)), id);
        }
        std::vector<Row> rows;
        const auto&      columns = table.schema.columns();
        std::size_t      row_number = 0;
        for (const json& row_spec : arrayField(params, "rows", id, type)) {
            ++row_number;
            if (!row_spec.is_array() || row_spec.size() != columns.size()) {
                throw PlanError("InvalidRow",
                                "Row " + std::to_string(row_number) + " must have "
                                    + std::to_string(columns.size()) + " values",
                                id);
            }
            std::vector<Value> values;
            for (std::size_t i = 0; i < columns.size(); ++i) {
                values.push_back(decodeValue(row_spec[i], columns[i].type, id,
                                             "Row " + std::to_string(row_number) + ", column '"
                                                 + columns[i].name + "'"));
            }
            rows.emplace_back(std::move(values));
        }
        return unwrap(InsertPlanNode::create(std::move(table), std::move(rows)), id);
    }

    if (type == "Update") {
        TableRef table = tableOf();
        auto     child = input(0);
        std::vector<SetClause> clauses;
        for (const json& set : arrayField(params, "sets", id, type)) {
            const std::string column = stringField(set, "column", id, "SET clause");
            auto              index  = table.schema.indexOf(column);
            if (!index.has_value()) {
                throw PlanError("ColumnNotFound",
                                "Table '" + table.table_name + "' has no column '" + column + "'",
                                id);
            }
            clauses.push_back(SetClause{
                *index, buildExpression(field(set, "expr", id, "SET clause"),
                                        child->outputSchema(), id)});
        }
        return unwrap(UpdatePlanNode::create(std::move(table), std::move(child),
                                             std::move(clauses)),
                      id);
    }

    if (type == "Delete") {
        TableRef table = tableOf();
        return unwrap(DeletePlanNode::create(std::move(table), input(0)), id);
    }

    if (type == "NestedLoopJoin") {
        auto left   = input(0);
        auto right  = input(1);
        auto joined = unwrap(NestedLoopJoinPlanNode::joinSchema(left->outputSchema(),
                                                                right->outputSchema()),
                             id);
        AbstractExpression::Ref predicate;
        if (params.contains("predicate") && !params.at("predicate").is_null()) {
            predicate = buildExpression(params.at("predicate"), joined, id);
        }
        std::size_t block_size = NestedLoopJoinPlanNode::DEFAULT_BLOCK_SIZE;
        if (params.contains("blockSize") && !params.at("blockSize").is_null()) {
            const Value size = decodeValue(params.at("blockSize"), ColumnType::INT64, id, "blockSize");
            const int64_t n  = std::get<int64_t>(size);
            if (n <= 0) {
                throw PlanError("PlanInvalid", "blockSize must be positive", id);
            }
            block_size = static_cast<std::size_t>(n);
        }
        return unwrap(NestedLoopJoinPlanNode::create(std::move(left), std::move(right),
                                                     std::move(predicate), block_size),
                      id);
    }

    throw PlanError("PlanInvalid", "Unknown node type '" + type + "'", id);
}

} // namespace

BuildResult buildPlan(const json& document, catalog::SystemCatalog& catalog) {
    BuildResult result;

    if (!document.is_object() || !document.contains("nodes") || !document.at("nodes").is_array()) {
        throw PlanError("PlanInvalid", "Plan must be an object with a 'nodes' array");
    }

    // ── nodes ────────────────────────────────────────────────────────────────
    std::vector<NodeSpec>       nodes;
    std::map<std::string, std::size_t> index_of;
    for (const json& entry : document.at("nodes")) {
        NodeSpec spec;
        spec.id   = stringField(entry, "id", {}, "Node");
        spec.type = stringField(entry, "type", spec.id, "Node");
        if (entry.contains("params") && entry.at("params").is_object()) {
            spec.params = entry.at("params");
        }
        if (!index_of.emplace(spec.id, nodes.size()).second) {
            throw PlanError("PlanInvalid", "Duplicate node id '" + spec.id + "'");
        }
        nodes.push_back(std::move(spec));
    }
    if (nodes.empty()) {
        result.plan_errors.push_back({{"code", "PlanInvalid"}, {"message", "The plan is empty"}});
        return result;
    }

    // ── edges: producer -> consumer, into the consumer's slot ────────────────
    struct Edge { std::size_t from; std::size_t to; std::size_t slot; };
    std::vector<Edge>                      edges;
    std::vector<std::vector<std::size_t>>  consumers(nodes.size());
    std::vector<std::vector<int>>          slot_edge(nodes.size());   // slot -> edge index or -1
    std::vector<std::size_t>               input_count(nodes.size(), 0);
    std::vector<std::size_t>               slots_wanted(nodes.size(), 0);
    std::vector<std::size_t>               slots_min(nodes.size(), 0);

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        try {
            slots_wanted[i] = expectedInputs(nodes[i].type, nodes[i].id, &slots_min[i]);
        } catch (const PlanError& error) {
            result.node_errors[nodes[i].id] = errorToJson(error);
            slots_wanted[i] = 0;
        }
        slot_edge[i].assign(slots_wanted[i], -1);
        nodes[i].inputs.resize(slots_wanted[i]);
    }

    if (document.contains("edges")) {
        if (!document.at("edges").is_array()) {
            throw PlanError("PlanInvalid", "'edges' must be an array");
        }
        for (const json& entry : document.at("edges")) {
            const std::string from = stringField(entry, "from", {}, "Edge");
            const std::string to   = stringField(entry, "to", {}, "Edge");
            const auto from_it = index_of.find(from);
            const auto to_it   = index_of.find(to);
            if (from_it == index_of.end() || to_it == index_of.end()) {
                throw PlanError("PlanInvalid", "Edge " + from + " -> " + to + " names an unknown node");
            }
            std::size_t slot = 0;
            if (entry.contains("slot") && entry.at("slot").is_number_integer()) {
                slot = entry.at("slot").get<std::size_t>();
            }
            const std::size_t target = to_it->second;
            if (from_it->second == target) {
                result.node_errors[to] = errorToJson(
                    PlanError("PlanInvalid", "A node cannot feed itself", to));
                continue;
            }
            if (slot >= slots_wanted[target]) {
                if (!result.node_errors.count(to)) {
                    result.node_errors[to] = errorToJson(PlanError(
                        "PlanInvalid",
                        nodes[target].type + " accepts "
                            + (slots_wanted[target] == 0
                                   ? std::string("no inputs")
                                   : "at most " + std::to_string(slots_wanted[target]) + " input(s)"),
                        to));
                }
                continue;
            }
            if (slot_edge[target][slot] != -1) {
                result.node_errors[to] = errorToJson(PlanError(
                    "PlanInvalid", "Input " + std::to_string(slot) + " has more than one connection", to));
                continue;
            }
            slot_edge[target][slot] = static_cast<int>(edges.size());
            edges.push_back({from_it->second, target, slot});
            consumers[from_it->second].push_back(target);
        }
    }

    // A node can feed only one parent: executors own their children.
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (consumers[i].size() > 1) {
            result.node_errors[nodes[i].id] = errorToJson(PlanError(
                "PlanInvalid",
                "Feeds " + std::to_string(consumers[i].size())
                    + " nodes; an operator's output can only go to one parent",
                nodes[i].id));
        }
    }

    // ── topological order (Kahn) ─────────────────────────────────────────────
    std::vector<std::size_t> pending(nodes.size(), 0);
    for (const Edge& edge : edges) {
        ++pending[edge.to];
    }
    std::deque<std::size_t> ready;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (pending[i] == 0) { ready.push_back(i); }
    }
    std::vector<std::size_t> order;
    while (!ready.empty()) {
        std::size_t current = ready.front();
        ready.pop_front();
        order.push_back(current);
        for (const Edge& edge : edges) {
            if (edge.from == current && --pending[edge.to] == 0) {
                ready.push_back(edge.to);
            }
        }
    }
    if (order.size() != nodes.size()) {
        result.plan_errors.push_back(
            {{"code", "PlanInvalid"}, {"message", "The plan contains a cycle"}});
        return result;
    }

    // ── build, producers first ───────────────────────────────────────────────
    std::vector<AbstractPlanNode::Ref> built(nodes.size());
    std::set<std::size_t>              failed;   // errored, or downstream of an error

    for (std::size_t current : order) {
        NodeSpec& node = nodes[current];

        bool blocked = result.node_errors.count(node.id) > 0;
        for (const Edge& edge : edges) {
            if (edge.to != current) { continue; }
            if (failed.count(edge.from) || built[edge.from] == nullptr) {
                blocked = true;
                continue;
            }
            // Take ownership only once this node is known to be buildable.
        }
        for (std::size_t slot = 0; slot < slots_min[current] && !blocked; ++slot) {
            if (slot_edge[current][slot] == -1) {
                result.node_errors[node.id] = errorToJson(PlanError(
                    "PlanInvalid", "Input " + std::to_string(slot) + " is not connected", node.id));
                blocked = true;
            }
        }
        if (blocked) {
            failed.insert(current);
            continue;
        }

        // The planner moves its inputs in, so keep a copy of each input schema for the
        // report first.
        for (std::size_t slot = 0; slot < slots_wanted[current]; ++slot) {
            if (slot_edge[current][slot] != -1) {
                node.inputs[slot] = std::move(built[edges[slot_edge[current][slot]].from]);
            }
        }

        try {
            built[current] = buildNode(node, catalog);
            result.schemas[node.id] = schemaToJson(built[current]->outputSchema());
        } catch (const PlanError& error) {
            result.node_errors[node.id] = errorToJson(error);
            failed.insert(current);
        }
    }

    // ── the plan's root: its single sink ─────────────────────────────────────
    std::vector<std::size_t> sinks;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (consumers[i].empty()) { sinks.push_back(i); }
    }
    if (sinks.size() > 1) {
        std::string names;
        for (std::size_t sink : sinks) {
            names += (names.empty() ? "" : ", ") + nodes[sink].id;
        }
        result.plan_errors.push_back(
            {{"code", "PlanInvalid"},
             {"message", "The plan has " + std::to_string(sinks.size())
                             + " unconnected outputs (" + names + "); it must end in exactly one"}});
    }

    if (result.node_errors.empty() && result.plan_errors.empty() && sinks.size() == 1) {
        result.root = std::move(built[sinks[0]]);
    }
    return result;
}

} // namespace playground
