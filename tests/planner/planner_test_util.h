// tests/planner/planner_test_util.h
#pragma once

#include "parser/parser.h"
#include "planner/binder.h"
#include "planner/catalog_reader.h"
#include "planner/logical_planner.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace planner_test {

// An in-memory CatalogReader: no disk, no buffer pool. It counts lookups so tests can
// assert that the binder asks the catalog about each table only once.
class FakeCatalog final : public planner::CatalogReader {
public:
    FakeCatalog() {
        using access_method::ColumnType;
        add("users", {{"id", ColumnType::INT32, 0},
                      {"name", ColumnType::VARCHAR, 32},
                      {"balance", ColumnType::DOUBLE, 0},
                      {"active", ColumnType::BOOLEAN, 0}});
        add("orders", {{"oid", ColumnType::INT32, 0},
                       {"user_id", ColumnType::INT32, 0},
                       {"total", ColumnType::DOUBLE, 0}});
        // `id` clashes with users.id, for ambiguity tests.
        add("profiles", {{"id", ColumnType::INT32, 0},
                         {"bio", ColumnType::VARCHAR, 100}});
        add("ledger", {{"id", ColumnType::INT64, 0},
                       {"amount", ColumnType::INT64, 0},
                       {"code", ColumnType::CHAR, 4}});
    }

    void add(const std::string& name, const std::vector<access_method::Column>& columns) {
        catalog::TableInfo info;
        info.table_id  = static_cast<storage::LogicalPageId>(tables_.size() + 10);
        info.table_name = name;
        info.file_name  = "table_" + name;
        for (const auto& c : columns) {
            info.columns.push_back(catalog::ColumnInfo{c.name, c.type, c.length});
        }
        tables_[name] = std::move(info);
    }

    storage::Result<catalog::TableInfo> getTableInfo(const std::string& name) override {
        ++lookups[name];
        if (fail_with_) {
            return storage::Result<catalog::TableInfo>::err(*fail_with_);
        }
        auto it = tables_.find(name);
        if (it == tables_.end()) {
            return storage::Result<catalog::TableInfo>::err(
                storage::Error::tableNotFound("No table named '" + name + "'"));
        }
        return storage::Result<catalog::TableInfo>::ok(it->second);
    }

    // Makes every lookup fail with this error.
    void failWith(storage::Error error) { fail_with_ = std::move(error); }

    std::map<std::string, int> lookups;

private:
    std::map<std::string, catalog::TableInfo> tables_;
    std::optional<storage::Error>             fail_with_;
};

// Parses and plans `sql`, returning the plan's S-expression, or
// "ERROR <Kind> <line:col: message>" if it fails to parse or plan.
inline std::string plan(const std::string& sql, FakeCatalog& catalog) {
    auto parsed = parser::parse(sql);
    if (parsed.isErr()) {
        return "PARSE ERROR " + parsed.error().toString();
    }
    auto planned = planner::planStatement(parsed.value(), catalog);
    if (planned.isErr()) {
        return std::string("ERROR ") + planner::planErrorKindName(planned.error().kind) + " " +
               planned.error().toString();
    }
    return planner::toString(*planned.value());
}

inline std::string plan(const std::string& sql) {
    FakeCatalog catalog;
    return plan(sql, catalog);
}

// Plans `sql` and returns the plan; the test must check the pointer is non-null.
inline planner::LogicalPlanRef planOrNull(const std::string& sql, FakeCatalog& catalog) {
    auto parsed = parser::parse(sql);
    if (parsed.isErr()) {
        return nullptr;
    }
    auto planned = planner::planStatement(parsed.value(), catalog);
    return planned.isOk() ? planned.take() : nullptr;
}

// The error kind and position of a statement that must fail, e.g. "ColumnNotFound 1:8".
inline std::string errorAt(const std::string& sql) {
    FakeCatalog catalog;
    auto parsed = parser::parse(sql);
    if (parsed.isErr()) {
        return "PARSE ERROR " + parsed.error().toString();
    }
    auto planned = planner::planStatement(parsed.value(), catalog);
    if (planned.isOk()) {
        return "OK";
    }
    const auto& e = planned.error();
    return std::string(planner::planErrorKindName(e.kind)) + " " + std::to_string(e.pos.line) +
           ":" + std::to_string(e.pos.column);
}

// The full message of a statement that must fail.
inline std::string errorMessage(const std::string& sql) {
    FakeCatalog catalog;
    auto parsed = parser::parse(sql);
    if (parsed.isErr()) {
        return "PARSE ERROR " + parsed.error().toString();
    }
    auto planned = planner::planStatement(parsed.value(), catalog);
    return planned.isOk() ? "OK" : planned.error().message;
}

} // namespace planner_test
