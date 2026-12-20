// tests/planner/dml_test.cpp
#include <gtest/gtest.h>

#include "planner_test_util.h"

using namespace planner_test;
using access_method::ColumnType;

// ─── INSERT ──────────────────────────────────────────────────────────────────

TEST(PlannerInsertTest, SingleRow) {
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'ann', 10.5, TRUE)"),
              "(insert users (row 1 'ann' 10.5 true))");
}

TEST(PlannerInsertTest, MultipleRows) {
    EXPECT_EQ(plan("INSERT INTO orders VALUES (1, 2, 3.0), (4, 5, 6.0)"),
              "(insert orders (row 1 2 3.0) (row 4 5 6.0))");
}

TEST(PlannerInsertTest, IsALeafWithAnAffectedRowsOutput) {
    FakeCatalog catalog;
    auto        p = planOrNull("INSERT INTO orders VALUES (1, 2, 3.0)", catalog);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->childCount(), 0u);
    ASSERT_EQ(p->output().size(), 1u);
    EXPECT_EQ(p->output()[0].name, planner::AFFECTED_ROWS_COLUMN);
    EXPECT_EQ(p->output()[0].type, ColumnType::INT64);
}

TEST(PlannerInsertTest, ValuesAreStoredAsTheColumnsExactType) {
    FakeCatalog catalog;
    auto        p = planOrNull("INSERT INTO ledger VALUES (1, 2, 'ab')", catalog);
    ASSERT_NE(p, nullptr);
    const auto* insert = planner::planAs<planner::LogicalInsert>(*p);
    ASSERT_NE(insert, nullptr);
    ASSERT_EQ(insert->rows.size(), 1u);
    const auto& row = insert->rows[0];
    // ledger.id and ledger.amount are INT64, though the literals fit in INT32.
    EXPECT_TRUE(std::holds_alternative<int64_t>(row.get(0)));
    EXPECT_TRUE(std::holds_alternative<int64_t>(row.get(1)));
    EXPECT_EQ(std::get<std::string>(row.get(2)), "ab");
}

TEST(PlannerInsertTest, Int32ColumnGetsAnInt32Value) {
    FakeCatalog catalog;
    auto        p = planOrNull("INSERT INTO orders VALUES (1, 2, 3.0)", catalog);
    ASSERT_NE(p, nullptr);
    const auto& row = planner::planAs<planner::LogicalInsert>(*p)->rows[0];
    EXPECT_TRUE(std::holds_alternative<int32_t>(row.get(0)));
    EXPECT_TRUE(std::holds_alternative<double>(row.get(2)));
}

TEST(PlannerInsertTest, IntegerWidensToDouble) {
    FakeCatalog catalog;
    auto        p = planOrNull("INSERT INTO orders VALUES (1, 2, 3)", catalog);
    ASSERT_NE(p, nullptr);
    const auto& row = planner::planAs<planner::LogicalInsert>(*p)->rows[0];
    ASSERT_TRUE(std::holds_alternative<double>(row.get(2)));
    EXPECT_EQ(std::get<double>(row.get(2)), 3.0);
}

TEST(PlannerInsertTest, Int64LiteralNarrowsWhenItFits) {
    EXPECT_EQ(plan("INSERT INTO orders VALUES (3000000000 - 2999999999, 2, 3.0)"),
              "(insert orders (row 1 2 3.0))");
}

TEST(PlannerInsertTest, TableCarriesItsCatalogEntry) {
    FakeCatalog catalog;
    auto        p = planOrNull("INSERT INTO users VALUES (1, 'a', 1.0, TRUE)", catalog);
    ASSERT_NE(p, nullptr);
    const auto* insert = planner::planAs<planner::LogicalInsert>(*p);
    EXPECT_EQ(insert->table.file_name, "table_users");
    EXPECT_EQ(insert->table.columns.size(), 4u);
    EXPECT_EQ(catalog.lookups["users"], 1);
}

TEST(PlannerInsertTest, UnknownTable) {
    EXPECT_EQ(errorAt("INSERT INTO nope VALUES (1)"), "TableNotFound 1:13");
    EXPECT_EQ(errorMessage("INSERT INTO nope VALUES (1)"), "no table named 'nope'");
}

TEST(PlannerInsertTest, TooFewValues) {
    EXPECT_EQ(errorAt("INSERT INTO users VALUES (1, 'a')"), "InvalidValue 1:27");
    EXPECT_EQ(errorMessage("INSERT INTO users VALUES (1, 'a')"),
              "table 'users' has 4 columns but 2 values were given");
}

TEST(PlannerInsertTest, TooManyValues) {
    EXPECT_EQ(errorMessage("INSERT INTO orders VALUES (1, 2, 3.0, 4)"),
              "table 'orders' has 3 columns but 4 values were given");
}

TEST(PlannerInsertTest, ArityIsCheckedPerRow) {
    EXPECT_EQ(errorAt("INSERT INTO orders VALUES (1, 2, 3.0), (4, 5)"), "InvalidValue 1:41");
}

TEST(PlannerInsertTest, WrongTypeNamesTheColumn) {
    EXPECT_EQ(errorAt("INSERT INTO users VALUES ('x', 'a', 1.0, TRUE)"), "TypeMismatch 1:27");
    EXPECT_EQ(errorMessage("INSERT INTO users VALUES ('x', 'a', 1.0, TRUE)"),
              "cannot store a VARCHAR value in INT32 column 'id'");
    EXPECT_EQ(errorMessage("INSERT INTO users VALUES (1, 2, 1.0, TRUE)"),
              "cannot store a INT32 value in VARCHAR column 'name'");
    EXPECT_EQ(errorMessage("INSERT INTO users VALUES (1, 'a', 1.0, 1)"),
              "cannot store a INT32 value in BOOLEAN column 'active'");
}

TEST(PlannerInsertTest, DoubleCannotGoIntoAnIntegerColumn) {
    EXPECT_EQ(errorAt("INSERT INTO orders VALUES (1.5, 2, 3.0)"), "TypeMismatch 1:28");
    EXPECT_EQ(errorMessage("INSERT INTO orders VALUES (1.5, 2, 3.0)"),
              "cannot store a DOUBLE value in INT32 column 'oid' without losing information");
}

TEST(PlannerInsertTest, Int32RangeIsChecked) {
    EXPECT_EQ(errorAt("INSERT INTO orders VALUES (3000000000, 2, 3.0)"), "InvalidValue 1:28");
    EXPECT_EQ(errorMessage("INSERT INTO orders VALUES (3000000000, 2, 3.0)"),
              "value 3000000000 is out of range for INT32 column 'oid'");
}

TEST(PlannerInsertTest, Int32LimitsAreAccepted) {
    EXPECT_EQ(plan("INSERT INTO orders VALUES (2147483647, -2147483648, 1.0)"),
              "(insert orders (row 2147483647 -2147483648 1.0))");
}

TEST(PlannerInsertTest, StringLongerThanTheColumn) {
    EXPECT_EQ(errorAt("INSERT INTO ledger VALUES (1, 2, 'abcde')"), "InvalidValue 1:34");
    EXPECT_EQ(errorMessage("INSERT INTO ledger VALUES (1, 2, 'abcde')"),
              "string of 5 bytes is longer than CHAR(4) column 'code'");
}

TEST(PlannerInsertTest, StringExactlyAsLongAsTheColumn) {
    EXPECT_EQ(plan("INSERT INTO ledger VALUES (1, 2, 'abcd')"),
              "(insert ledger (row 1 2 'abcd'))");
}

TEST(PlannerInsertTest, ColumnReferenceIsNotAllowed) {
    EXPECT_EQ(errorAt("INSERT INTO orders VALUES (oid, 2, 3.0)"), "InvalidValue 1:28");
    EXPECT_EQ(errorMessage("INSERT INTO orders VALUES (oid, 2, 3.0)"),
              "column 'oid' cannot be used here; only constants are allowed in VALUES");
}

TEST(PlannerInsertTest, ConstantTypeErrorsAreCaughtBeforeFolding) {
    EXPECT_EQ(errorAt("INSERT INTO orders VALUES (1 + 'a', 2, 3.0)"), "TypeMismatch 1:30");
}

// ─── UPDATE ──────────────────────────────────────────────────────────────────

TEST(PlannerUpdateTest, WithoutWhere) {
    EXPECT_EQ(plan("UPDATE users SET name = 'bob'"),
              "(update users (set name 'bob') (scan users))");
}

TEST(PlannerUpdateTest, WithWhere) {
    EXPECT_EQ(plan("UPDATE users SET active = FALSE WHERE id = 3"),
              "(update users (set active false) (filter (= users.id 3) (scan users)))");
}

TEST(PlannerUpdateTest, SeveralAssignments) {
    EXPECT_EQ(plan("UPDATE users SET name = 'x', balance = 0.0"),
              "(update users (set name 'x') (set balance 0.0) (scan users))");
}

TEST(PlannerUpdateTest, AssignmentMayReferenceTheRow) {
    EXPECT_EQ(plan("UPDATE users SET balance = balance * 1.1 WHERE active"),
              "(update users (set balance (* users.balance 1.1)) "
              "(filter users.active (scan users)))");
}

TEST(PlannerUpdateTest, AssignmentCanReadAnotherColumn) {
    EXPECT_EQ(plan("UPDATE users SET balance = id"),
              "(update users (set balance users.id) (scan users))");
}

TEST(PlannerUpdateTest, ConstantAssignmentsAreFoldedAndCoerced) {
    // 1 + 1 is an INT32 constant going into a DOUBLE column.
    EXPECT_EQ(plan("UPDATE users SET balance = 1 + 1"),
              "(update users (set balance 2.0) (scan users))");
}

TEST(PlannerUpdateTest, ConstantRangeIsChecked) {
    EXPECT_EQ(errorAt("UPDATE orders SET oid = 3000000000"), "InvalidValue 1:25");
}

TEST(PlannerUpdateTest, ConstantStringLengthIsChecked) {
    EXPECT_EQ(errorAt("UPDATE ledger SET code = 'toolong'"), "InvalidValue 1:26");
}

TEST(PlannerUpdateTest, ChildIsAScanOptionallyUnderAFilter) {
    FakeCatalog catalog;
    auto        p = planOrNull("UPDATE users SET name = 'x' WHERE id = 1", catalog);
    ASSERT_NE(p, nullptr);
    const auto* update = planner::planAs<planner::LogicalUpdate>(*p);
    ASSERT_NE(update, nullptr);
    ASSERT_EQ(update->childCount(), 1u);
    ASSERT_EQ(update->childAt(0)->kind, planner::LogicalPlanKind::Filter);
    EXPECT_EQ(update->childAt(0)->childAt(0)->kind, planner::LogicalPlanKind::Scan);
    // The child yields whole rows of the table, which is what an Update needs.
    EXPECT_EQ(update->childAt(0)->output().size(), 4u);
}

TEST(PlannerUpdateTest, AssignmentsRecordTheColumnOrdinal) {
    FakeCatalog catalog;
    auto        p = planOrNull("UPDATE users SET active = TRUE, name = 'x'", catalog);
    ASSERT_NE(p, nullptr);
    const auto* update = planner::planAs<planner::LogicalUpdate>(*p);
    ASSERT_EQ(update->assignments.size(), 2u);
    EXPECT_EQ(update->assignments[0].column_index, 3u);
    EXPECT_EQ(update->assignments[1].column_index, 1u);
}

TEST(PlannerUpdateTest, OutputIsAffectedRows) {
    FakeCatalog catalog;
    auto        p = planOrNull("UPDATE users SET name = 'x'", catalog);
    ASSERT_NE(p, nullptr);
    ASSERT_EQ(p->output().size(), 1u);
    EXPECT_EQ(p->output()[0].name, planner::AFFECTED_ROWS_COLUMN);
}

TEST(PlannerUpdateTest, UnknownTable) {
    EXPECT_EQ(errorAt("UPDATE nope SET a = 1"), "TableNotFound 1:8");
}

TEST(PlannerUpdateTest, UnknownTargetColumn) {
    EXPECT_EQ(errorAt("UPDATE users SET nope = 1"), "ColumnNotFound 1:18");
    EXPECT_EQ(errorMessage("UPDATE users SET nope = 1"), "no column 'nope' in 'users'");
}

TEST(PlannerUpdateTest, UnknownColumnInTheValue) {
    EXPECT_EQ(errorAt("UPDATE users SET balance = nope"), "ColumnNotFound 1:28");
}

TEST(PlannerUpdateTest, ColumnAssignedTwice) {
    EXPECT_EQ(errorAt("UPDATE users SET id = 1, id = 2"), "DuplicateColumn 1:26");
    EXPECT_EQ(errorMessage("UPDATE users SET id = 1, id = 2"),
              "column 'id' is assigned more than once");
}

TEST(PlannerUpdateTest, WrongType) {
    EXPECT_EQ(errorAt("UPDATE users SET id = 'x'"), "TypeMismatch 1:23");
    EXPECT_EQ(errorMessage("UPDATE users SET id = 'x'"),
              "cannot store a VARCHAR value in INT32 column 'id'");
}

TEST(PlannerUpdateTest, DoubleExpressionCannotGoIntoAnIntegerColumn) {
    EXPECT_EQ(errorMessage("UPDATE users SET id = balance"),
              "cannot store a DOUBLE value in INT32 column 'id' without losing information");
}

TEST(PlannerUpdateTest, NonConstantInt64CannotGoIntoAnInt32Column) {
    // ledger.id is INT64; storing it in INT32 orders.oid would need a runtime narrowing.
    EXPECT_EQ(errorMessage("UPDATE orders SET oid = oid + 3000000000"),
              "cannot store a INT64 value in INT32 column 'oid' without losing information");
}

TEST(PlannerUpdateTest, NonConstantInt32CanGoIntoAnInt64Column) {
    EXPECT_EQ(plan("UPDATE ledger SET amount = amount + 1"),
              "(update ledger (set amount (+ ledger.amount 1)) (scan ledger))");
}

TEST(PlannerUpdateTest, WhereMustBeBoolean) {
    EXPECT_EQ(errorAt("UPDATE users SET id = 1 WHERE id"), "TypeMismatch 1:31");
}

TEST(PlannerUpdateTest, WhereColumnMustExist) {
    EXPECT_EQ(errorAt("UPDATE users SET id = 1 WHERE nope = 1"), "ColumnNotFound 1:31");
}

TEST(PlannerUpdateTest, ConstantDivisionByZeroInAssignment) {
    EXPECT_EQ(errorAt("UPDATE users SET id = 1 / 0"), "InvalidValue 1:25");
}

// ─── DELETE ──────────────────────────────────────────────────────────────────

TEST(PlannerDeleteTest, WithoutWhere) {
    EXPECT_EQ(plan("DELETE FROM users"), "(delete users (scan users))");
}

TEST(PlannerDeleteTest, WithWhere) {
    EXPECT_EQ(plan("DELETE FROM users WHERE id = 1 AND NOT active"),
              "(delete users (filter (and (= users.id 1) (not users.active)) (scan users)))");
}

TEST(PlannerDeleteTest, ChildIsAScanOptionallyUnderAFilter) {
    FakeCatalog catalog;
    auto        p = planOrNull("DELETE FROM users WHERE id = 1", catalog);
    ASSERT_NE(p, nullptr);
    ASSERT_EQ(p->kind, planner::LogicalPlanKind::Delete);
    ASSERT_EQ(p->childAt(0)->kind, planner::LogicalPlanKind::Filter);
    EXPECT_EQ(p->childAt(0)->childAt(0)->kind, planner::LogicalPlanKind::Scan);
    EXPECT_EQ(p->output()[0].name, planner::AFFECTED_ROWS_COLUMN);
}

TEST(PlannerDeleteTest, UnknownTable) {
    EXPECT_EQ(errorAt("DELETE FROM nope"), "TableNotFound 1:13");
}

TEST(PlannerDeleteTest, WhereMustBeBoolean) {
    EXPECT_EQ(errorAt("DELETE FROM users WHERE id + 1"), "TypeMismatch 1:28");
}

TEST(PlannerDeleteTest, WhereColumnMustExist) {
    EXPECT_EQ(errorAt("DELETE FROM users WHERE nope"), "ColumnNotFound 1:25");
}

TEST(PlannerDeleteTest, QualifiedColumnUsesTheTableName) {
    EXPECT_EQ(plan("DELETE FROM users WHERE users.id = 1"),
              "(delete users (filter (= users.id 1) (scan users)))");
}
