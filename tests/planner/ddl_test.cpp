// tests/planner/ddl_test.cpp
#include <gtest/gtest.h>

#include "planner_test_util.h"

using namespace planner_test;
using access_method::ColumnType;

// ─── CREATE TABLE ────────────────────────────────────────────────────────────

TEST(PlannerCreateTest, NewTable) {
    EXPECT_EQ(plan("CREATE TABLE items (id INT, label VARCHAR(20), price DOUBLE, ok BOOL, "
                   "big BIGINT, tag CHAR(3))"),
              "(create-table items (id INT32) (label VARCHAR 20) (price DOUBLE) (ok BOOLEAN) "
              "(big INT64) (tag CHAR 3))");
}

TEST(PlannerCreateTest, ColumnsArePassedThroughForThePhysicalPlanner) {
    FakeCatalog catalog;
    auto        p = planOrNull("CREATE TABLE items (id INT, label VARCHAR(20))", catalog);
    ASSERT_NE(p, nullptr);
    const auto* create = planner::planAs<planner::LogicalCreateTable>(*p);
    ASSERT_NE(create, nullptr);
    EXPECT_EQ(create->table_name, "items");
    ASSERT_EQ(create->columns.size(), 2u);
    EXPECT_EQ(create->columns[1].name, "label");
    EXPECT_EQ(create->columns[1].type, ColumnType::VARCHAR);
    EXPECT_EQ(create->columns[1].length, 20u);
    EXPECT_FALSE(create->if_not_exists);
    EXPECT_FALSE(create->no_op);
}

TEST(PlannerCreateTest, IsALeafWithAnAffectedRowsOutput) {
    FakeCatalog catalog;
    auto        p = planOrNull("CREATE TABLE items (id INT)", catalog);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->childCount(), 0u);
    ASSERT_EQ(p->output().size(), 1u);
    EXPECT_EQ(p->output()[0].name, planner::AFFECTED_ROWS_COLUMN);
}

TEST(PlannerCreateTest, ExistingTableIsAnError) {
    EXPECT_EQ(errorAt("CREATE TABLE users (id INT)"), "TableExists 1:14");
    EXPECT_EQ(errorMessage("CREATE TABLE users (id INT)"), "table 'users' already exists");
}

TEST(PlannerCreateTest, IfNotExistsOnANewTableCreatesIt) {
    EXPECT_EQ(plan("CREATE TABLE IF NOT EXISTS items (id INT)"),
              "(create-table if-not-exists items (id INT32))");
}

TEST(PlannerCreateTest, IfNotExistsOnAnExistingTableIsANoOp) {
    EXPECT_EQ(plan("CREATE TABLE IF NOT EXISTS users (id INT)"),
              "(create-table if-not-exists no-op users (id INT32))");
    FakeCatalog catalog;
    auto        p = planOrNull("CREATE TABLE IF NOT EXISTS users (id INT)", catalog);
    ASSERT_NE(p, nullptr);
    EXPECT_TRUE(planner::planAs<planner::LogicalCreateTable>(*p)->no_op);
}

TEST(PlannerCreateTest, DuplicateColumnNamesAreInvalid) {
    EXPECT_EQ(errorAt("CREATE TABLE items (a INT, a INT)"), "InvalidSchema 1:14");
}

TEST(PlannerCreateTest, OversizedColumnNameIsInvalid) {
    const std::string name(32, 'x');
    EXPECT_EQ(errorAt("CREATE TABLE items (" + name + " INT)"), "InvalidSchema 1:14");
}

TEST(PlannerCreateTest, InvalidSchemaIsReportedEvenWhenTheTableExists) {
    EXPECT_EQ(errorAt("CREATE TABLE IF NOT EXISTS users (a INT, a INT)"), "InvalidSchema 1:28");
}

// ─── DROP TABLE ──────────────────────────────────────────────────────────────

TEST(PlannerDropTest, ExistingTable) {
    EXPECT_EQ(plan("DROP TABLE users"), "(drop-table users)");
}

TEST(PlannerDropTest, CarriesTheCatalogEntry) {
    FakeCatalog catalog;
    auto        p = planOrNull("DROP TABLE users", catalog);
    ASSERT_NE(p, nullptr);
    const auto* drop = planner::planAs<planner::LogicalDropTable>(*p);
    ASSERT_NE(drop, nullptr);
    ASSERT_TRUE(drop->table.has_value());
    EXPECT_EQ(drop->table->file_name, "table_users");
    EXPECT_FALSE(drop->no_op);
    EXPECT_EQ(p->childCount(), 0u);
    EXPECT_EQ(p->output()[0].name, planner::AFFECTED_ROWS_COLUMN);
}

TEST(PlannerDropTest, MissingTableIsAnError) {
    EXPECT_EQ(errorAt("DROP TABLE nope"), "TableNotFound 1:12");
    EXPECT_EQ(errorMessage("DROP TABLE nope"), "no table named 'nope'");
}

TEST(PlannerDropTest, IfExistsOnAnExistingTable) {
    EXPECT_EQ(plan("DROP TABLE IF EXISTS users"), "(drop-table if-exists users)");
}

TEST(PlannerDropTest, IfExistsOnAMissingTableIsANoOp) {
    EXPECT_EQ(plan("DROP TABLE IF EXISTS nope"), "(drop-table if-exists no-op nope)");
    FakeCatalog catalog;
    auto        p = planOrNull("DROP TABLE IF EXISTS nope", catalog);
    ASSERT_NE(p, nullptr);
    const auto* drop = planner::planAs<planner::LogicalDropTable>(*p);
    EXPECT_TRUE(drop->no_op);
    EXPECT_FALSE(drop->table.has_value());
}

TEST(PlannerDropTest, CatalogFailureIsNotMistakenForAMissingTable) {
    FakeCatalog catalog;
    catalog.failWith(storage::Error::catalogCorrupted("boom"));
    EXPECT_EQ(plan("DROP TABLE IF EXISTS users", catalog), "ERROR Catalog 1:22: boom");
    EXPECT_EQ(plan("CREATE TABLE IF NOT EXISTS users (id INT)", catalog),
              "ERROR Catalog 1:28: boom");
}
