// src/execution/include/execution/plans/create_table_plan_node.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/schema.h"
#include "execution/plans/abstract_plan_node.h"

#include <cstddef>
#include <string>
#include <vector>

namespace execution {

// Prefix of every table's backing file name: table "users" lives in "table_users".
inline constexpr const char* TABLE_FILE_PREFIX = "table_";

// Longest table name whose backing file name still fits the page directory's file
// registry (59 usable bytes, less the TABLE_FILE_PREFIX).
inline constexpr std::size_t MAX_TABLE_NAME_LENGTH = 53;

// DDL as a plan: creates a table and registers it in the catalog. A leaf node whose
// output schema is affectedRowsSchema(), holding one row with the value 0.
class CreateTablePlanNode final : public AbstractPlanNode {
public:
    // Fails with PlanInvalid if the name is empty, longer than MAX_TABLE_NAME_LENGTH
    // or contains anything outside [A-Za-z0-9_] (it becomes part of a file name), and
    // with SchemaInvalid if the columns do not form a valid Schema.
    static storage::Result<AbstractPlanNode::Ref>
        create(std::string table_name, std::vector<access_method::Column> columns);

    PlanNodeType type() const override { return PlanNodeType::CreateTable; }

    const std::string&           tableName() const { return table_name_; }
    const std::string&           fileName()  const { return file_name_; }
    const access_method::Schema& tableSchema() const { return table_schema_; }

private:
    CreateTablePlanNode(access_method::Schema output_schema, std::string table_name,
                        std::string file_name, access_method::Schema table_schema);

    std::string           table_name_;
    std::string           file_name_;
    access_method::Schema table_schema_;
};

} // namespace execution
