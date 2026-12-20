// src/execution/src/create_table_plan_node.cpp
#include "execution/plans/create_table_plan_node.h"

#include "execution/plan_common.h"

#include <cctype>

namespace execution {

using access_method::Column;
using access_method::Schema;
using storage::Error;
using storage::Result;

namespace {

bool isValidTableName(const std::string& name) {
    if (name.empty() || name.size() > MAX_TABLE_NAME_LENGTH) {
        return false;
    }
    for (unsigned char c : name) {
        if (!std::isalnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

} // namespace

CreateTablePlanNode::CreateTablePlanNode(Schema output_schema, std::string table_name,
                                         std::string file_name, Schema table_schema)
    : AbstractPlanNode(std::move(output_schema), {}), table_name_(std::move(table_name)),
      file_name_(std::move(file_name)), table_schema_(std::move(table_schema)) {}

Result<AbstractPlanNode::Ref> CreateTablePlanNode::create(std::string         table_name,
                                                          std::vector<Column> columns) {
    if (!isValidTableName(table_name)) {
        return Result<AbstractPlanNode::Ref>::err(Error::planInvalid(
            "Table name must be 1-" + std::to_string(MAX_TABLE_NAME_LENGTH)
            + " characters from [A-Za-z0-9_], got '" + table_name + "'"));
    }

    auto table_schema = Schema::create(std::move(columns));
    if (table_schema.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(table_schema.error());
    }
    auto output_schema = affectedRowsSchema();
    if (output_schema.isErr()) {
        return Result<AbstractPlanNode::Ref>::err(output_schema.error());
    }

    std::string file_name = std::string(TABLE_FILE_PREFIX) + table_name;
    return Result<AbstractPlanNode::Ref>::ok(AbstractPlanNode::Ref(new CreateTablePlanNode(
        output_schema.take(), std::move(table_name), std::move(file_name),
        table_schema.take())));
}

} // namespace execution
