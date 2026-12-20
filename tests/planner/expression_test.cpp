// tests/planner/expression_test.cpp
//
// Expression binding: name resolution, typing and constant folding, observed through a
// one-table SELECT so the whole bound expression prints.
#include <gtest/gtest.h>

#include "planner_test_util.h"

using namespace planner_test;

namespace {

// The plan of `SELECT <expr> AS e FROM users`.
std::string select(const std::string& expr) {
    return plan("SELECT " + expr + " AS e FROM users");
}

std::string projected(const std::string& expr) {
    return "(project ((as " + expr + " e)) (scan users))";
}

planner::LogicalPlanRef selectPlan(const std::string& expr) {
    FakeCatalog catalog;
    return planOrNull("SELECT " + expr + " AS e FROM users", catalog);
}

// The type of the single projected column of `SELECT <expr> FROM users`.
access_method::ColumnType typeOfSelect(const std::string& expr) {
    auto plan = selectPlan(expr);
    EXPECT_NE(plan, nullptr) << expr;
    return plan->output().at(0).type;
}

} // namespace

using access_method::ColumnType;

// ─── Literals ────────────────────────────────────────────────────────────────

TEST(PlannerExprTest, IntegerLiteralsFittingInt32AreInt32) {
    EXPECT_EQ(typeOfSelect("1"), ColumnType::INT32);
    EXPECT_EQ(typeOfSelect("2147483647"), ColumnType::INT32);
    EXPECT_EQ(typeOfSelect("-2147483648"), ColumnType::INT32);
}

TEST(PlannerExprTest, LargerIntegerLiteralsAreInt64) {
    EXPECT_EQ(typeOfSelect("2147483648"), ColumnType::INT64);
    EXPECT_EQ(typeOfSelect("-2147483649"), ColumnType::INT64);
    EXPECT_EQ(typeOfSelect("9223372036854775807"), ColumnType::INT64);
}

TEST(PlannerExprTest, OtherLiteralTypes) {
    EXPECT_EQ(typeOfSelect("1.5"), ColumnType::DOUBLE);
    EXPECT_EQ(typeOfSelect("TRUE"), ColumnType::BOOLEAN);
    EXPECT_EQ(typeOfSelect("'abc'"), ColumnType::VARCHAR);
}

TEST(PlannerExprTest, LiteralsPrint) {
    EXPECT_EQ(select("42"), projected("42"));
    EXPECT_EQ(select("1.0"), projected("1.0"));
    EXPECT_EQ(select("'it''s'"), projected("'it''s'"));
    EXPECT_EQ(select("TRUE"), projected("true"));
}

// ─── Column references ───────────────────────────────────────────────────────

TEST(PlannerExprTest, ColumnTakesItsCatalogType) {
    EXPECT_EQ(typeOfSelect("id"), ColumnType::INT32);
    EXPECT_EQ(typeOfSelect("name"), ColumnType::VARCHAR);
    EXPECT_EQ(typeOfSelect("balance"), ColumnType::DOUBLE);
    EXPECT_EQ(typeOfSelect("active"), ColumnType::BOOLEAN);
}

TEST(PlannerExprTest, ColumnKeepsTheDeclaredLength) {
    auto plan = selectPlan("name");
    ASSERT_NE(plan, nullptr);
    EXPECT_EQ(plan->output().at(0).length, 32u);
}

TEST(PlannerExprTest, ColumnResolvesToItsOrdinal) {
    auto plan = selectPlan("balance");
    ASSERT_NE(plan, nullptr);
    const auto& source = plan->output().at(0).source;
    ASSERT_TRUE(source.has_value());
    EXPECT_EQ(source->relation, 0u);
    EXPECT_EQ(source->ordinal, 2u);
}

TEST(PlannerExprTest, QualifiedColumn) {
    // Named as the column itself, so the project item prints bare.
    EXPECT_EQ(plan("SELECT users.id FROM users"), "(project (users.id) (scan users))");
}

TEST(PlannerExprTest, ColumnNamesAreCaseSensitive) {
    EXPECT_EQ(errorAt("SELECT ID FROM users"), "ColumnNotFound 1:8");
}

// ─── Arithmetic typing ───────────────────────────────────────────────────────

TEST(PlannerExprTest, ArithmeticPromotesToTheWiderType) {
    EXPECT_EQ(typeOfSelect("id + 1"), ColumnType::INT32);
    EXPECT_EQ(typeOfSelect("id + 3000000000"), ColumnType::INT64);
    EXPECT_EQ(typeOfSelect("id + 1.5"), ColumnType::DOUBLE);
    EXPECT_EQ(typeOfSelect("balance * 2"), ColumnType::DOUBLE);
    EXPECT_EQ(typeOfSelect("id / id"), ColumnType::INT32);
}

TEST(PlannerExprTest, NegationKeepsTheOperandType) {
    EXPECT_EQ(typeOfSelect("-id"), ColumnType::INT32);
    EXPECT_EQ(typeOfSelect("-balance"), ColumnType::DOUBLE);
}

TEST(PlannerExprTest, ArithmeticPrintsInPrecedenceOrder) {
    EXPECT_EQ(select("id + 1 * 2"), projected("(+ users.id (* 1 2))"));
    EXPECT_EQ(select("(id + 1) * 2"), projected("(* (+ users.id 1) 2)"));
    EXPECT_EQ(select("-id"), projected("(neg users.id)"));
}

TEST(PlannerExprTest, ArithmeticOnNonNumbersIsRejected) {
    EXPECT_EQ(errorAt("SELECT name + 1 FROM users"), "TypeMismatch 1:13");
    EXPECT_EQ(errorAt("SELECT active * 2 FROM users"), "TypeMismatch 1:15");
    EXPECT_EQ(errorMessage("SELECT name + 1 FROM users"),
              "'+' needs numeric operands, got VARCHAR and INT32");
}

TEST(PlannerExprTest, NegatingANonNumberIsRejected) {
    EXPECT_EQ(errorAt("SELECT -name FROM users"), "TypeMismatch 1:8");
    EXPECT_EQ(errorAt("SELECT -active FROM users"), "TypeMismatch 1:8");
}

// ─── Comparisons ─────────────────────────────────────────────────────────────

TEST(PlannerExprTest, ComparisonIsBoolean) {
    EXPECT_EQ(typeOfSelect("id = 1"), ColumnType::BOOLEAN);
    EXPECT_EQ(typeOfSelect("name <> 'bob'"), ColumnType::BOOLEAN);
    EXPECT_EQ(typeOfSelect("active = TRUE"), ColumnType::BOOLEAN);
}

TEST(PlannerExprTest, NumericTypesCompareFreely) {
    EXPECT_EQ(select("id < balance"), projected("(< users.id users.balance)"));
    EXPECT_EQ(select("id >= 3000000000"), projected("(>= users.id 3000000000)"));
}

TEST(PlannerExprTest, AllComparisonOperatorsPrint) {
    EXPECT_EQ(select("id = 1"), projected("(= users.id 1)"));
    EXPECT_EQ(select("id <> 1"), projected("(<> users.id 1)"));
    EXPECT_EQ(select("id != 1"), projected("(<> users.id 1)"));
    EXPECT_EQ(select("id < 1"), projected("(< users.id 1)"));
    EXPECT_EQ(select("id <= 1"), projected("(<= users.id 1)"));
    EXPECT_EQ(select("id > 1"), projected("(> users.id 1)"));
    EXPECT_EQ(select("id >= 1"), projected("(>= users.id 1)"));
}

TEST(PlannerExprTest, CrossCategoryComparisonIsRejected) {
    EXPECT_EQ(errorAt("SELECT id = 'x' FROM users"), "TypeMismatch 1:11");
    EXPECT_EQ(errorMessage("SELECT id = 'x' FROM users"),
              "cannot compare INT32 and VARCHAR with '='");
    EXPECT_EQ(errorAt("SELECT name < 1 FROM users"), "TypeMismatch 1:13");
    EXPECT_EQ(errorAt("SELECT active = 1 FROM users"), "TypeMismatch 1:15");
}

// ─── Boolean connectives ─────────────────────────────────────────────────────

TEST(PlannerExprTest, BooleanConnectives) {
    EXPECT_EQ(select("active AND id > 1"), projected("(and users.active (> users.id 1))"));
    EXPECT_EQ(select("active OR NOT active"), projected("(or users.active (not users.active))"));
    EXPECT_EQ(typeOfSelect("NOT active"), ColumnType::BOOLEAN);
}

TEST(PlannerExprTest, ConnectivesNeedBooleans) {
    EXPECT_EQ(errorAt("SELECT id AND active FROM users"), "TypeMismatch 1:11");
    EXPECT_EQ(errorAt("SELECT active OR 1 FROM users"), "TypeMismatch 1:15");
    EXPECT_EQ(errorAt("SELECT NOT id FROM users"), "TypeMismatch 1:8");
    EXPECT_EQ(errorMessage("SELECT NOT id FROM users"), "NOT needs a BOOLEAN operand, got INT32");
}

// ─── Name resolution errors ──────────────────────────────────────────────────

TEST(PlannerExprTest, UnknownColumn) {
    EXPECT_EQ(errorAt("SELECT nope FROM users"), "ColumnNotFound 1:8");
    EXPECT_EQ(errorMessage("SELECT nope FROM users"), "no column named 'nope'");
}

TEST(PlannerExprTest, UnknownColumnPositionPointsAtTheColumn) {
    EXPECT_EQ(errorAt("SELECT id, nope FROM users"), "ColumnNotFound 1:12");
    EXPECT_EQ(errorAt("SELECT id FROM users WHERE nope = 1"), "ColumnNotFound 1:28");
}

TEST(PlannerExprTest, UnknownColumnInsideAnExpression) {
    EXPECT_EQ(errorAt("SELECT id + nope FROM users"), "ColumnNotFound 1:13");
}

TEST(PlannerExprTest, UnknownQualifier) {
    EXPECT_EQ(errorAt("SELECT x.id FROM users"), "TableNotFound 1:8");
    EXPECT_EQ(errorMessage("SELECT x.id FROM users"), "no table or alias named 'x' in this query");
}

TEST(PlannerExprTest, UnknownColumnInKnownTable) {
    EXPECT_EQ(errorAt("SELECT users.nope FROM users"), "ColumnNotFound 1:8");
    EXPECT_EQ(errorMessage("SELECT users.nope FROM users"), "no column 'nope' in 'users'");
}

// ─── Constant folding (via INSERT, which requires constants) ─────────────────

namespace {
std::string insert(const std::string& values) {
    return plan("INSERT INTO ledger VALUES " + values);
}
} // namespace

TEST(PlannerFoldTest, ArithmeticIsEvaluatedAtPlanTime) {
    EXPECT_EQ(insert("(1 + 2 * 3, 10 - 4, 'abc')"), "(insert ledger (row 7 6 'abc'))");
    EXPECT_EQ(insert("(7 / 2, 7 / -2, 'a')"), "(insert ledger (row 3 -3 'a'))");
}

TEST(PlannerFoldTest, DoubleArithmetic) {
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.5 * 2, TRUE)"),
              "(insert users (row 1 'a' 3.0 true))");
}

TEST(PlannerFoldTest, BooleanLogicAndComparisonsFold) {
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.0, 1 < 2 AND NOT FALSE)"),
              "(insert users (row 1 'a' 1.0 true))");
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.0, 'a' = 'b')"),
              "(insert users (row 1 'a' 1.0 false))");
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.0, 2 >= 2.0)"),
              "(insert users (row 1 'a' 1.0 true))");
}

TEST(PlannerFoldTest, NegationFolds) {
    EXPECT_EQ(plan("INSERT INTO users VALUES (-(1 + 2), 'a', -(1.5), TRUE)"),
              "(insert users (row -3 'a' -1.5 true))");
}

TEST(PlannerFoldTest, IntegerDivisionByZeroIsAPlanError) {
    EXPECT_EQ(errorAt("INSERT INTO ledger VALUES (1 / 0, 1, 'a')"), "InvalidValue 1:30");
    EXPECT_EQ(errorMessage("INSERT INTO ledger VALUES (1 / 0, 1, 'a')"),
              "division by zero in constant expression");
}

TEST(PlannerFoldTest, DoubleDivisionByZeroIsAPlanError) {
    EXPECT_EQ(errorAt("INSERT INTO users VALUES (1, 'a', 1.0 / 0.0, TRUE)"), "InvalidValue 1:39");
}

TEST(PlannerFoldTest, Int32OverflowIsAPlanError) {
    EXPECT_EQ(errorAt("INSERT INTO users VALUES (2147483647 + 1, 'a', 1.0, TRUE)"),
              "InvalidValue 1:38");
    EXPECT_EQ(errorMessage("INSERT INTO users VALUES (2147483647 + 1, 'a', 1.0, TRUE)"),
              "numeric overflow in constant expression");
}

TEST(PlannerFoldTest, Int64OverflowIsAPlanError) {
    EXPECT_EQ(errorAt("INSERT INTO ledger VALUES (9223372036854775807 + 1, 1, 'a')"),
              "InvalidValue 1:48");
}

TEST(PlannerFoldTest, ShortCircuitSkipsAnErrorInTheUnusedBranch) {
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.0, FALSE AND 1 / 0 = 1)"),
              "(insert users (row 1 'a' 1.0 false))");
    EXPECT_EQ(plan("INSERT INTO users VALUES (1, 'a', 1.0, TRUE OR 1 / 0 = 1)"),
              "(insert users (row 1 'a' 1.0 true))");
}

TEST(PlannerFoldTest, ColumnsAreNotConstants) {
    EXPECT_EQ(errorAt("INSERT INTO users VALUES (id, 'a', 1.0, TRUE)"), "InvalidValue 1:27");
}
