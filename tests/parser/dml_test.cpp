// tests/parser/dml_test.cpp -- INSERT, UPDATE and DELETE.
#include <gtest/gtest.h>
#include "parser/ast.h"
#include "parser/parser.h"
#include "parser_test_util.h"

#include <string>

using namespace parser;
using parser_test::as;
using parser_test::errorOf;
using parser_test::sexp;

namespace {

// ---- INSERT ---------------------------------------------------------------

TEST(ParserInsertTest, SingleRow) {
    EXPECT_EQ(sexp("INSERT INTO users VALUES (1, 'alice', 10.5, TRUE)"),
              "(insert users (row 1 'alice' 10.5 true))");
}

TEST(ParserInsertTest, MultipleRows) {
    EXPECT_EQ(sexp("INSERT INTO t VALUES (1, 'a'), (2, 'b'), (3, 'c')"),
              "(insert t (row 1 'a') (row 2 'b') (row 3 'c'))");
}

TEST(ParserInsertTest, KeywordsAreCaseInsensitive) {
    EXPECT_EQ(sexp("insert into t values (1)"), "(insert t (row 1))");
}

TEST(ParserInsertTest, ValuesMayBeExpressions) {
    EXPECT_EQ(sexp("INSERT INTO t VALUES (1 + 2, -3, -2.5, 'x')"),
              "(insert t (row (+ 1 2) -3 -2.5 'x'))");
}

TEST(ParserInsertTest, NegativeLiteralsAreFolded) {
    auto result = parse("INSERT INTO t VALUES (-7)");
    const auto* insert = as<InsertStatement>(result);
    ASSERT_NE(insert, nullptr);
    const auto* literal = exprAs<LiteralExpr>(*insert->rows[0][0]);
    ASSERT_NE(literal, nullptr);
    EXPECT_EQ(std::get<int64_t>(literal->value), -7);
}

TEST(ParserInsertTest, StringWithEscapedQuoteAndSemicolon) {
    EXPECT_EQ(sexp("INSERT INTO t VALUES ('it''s; ok');"), "(insert t (row 'it''s; ok'))");
}

TEST(ParserInsertTest, ShapeOfTheAst) {
    auto result = parse("INSERT INTO t VALUES (1, 2), (3, 4)");
    const auto* insert = as<InsertStatement>(result);
    ASSERT_NE(insert, nullptr);
    EXPECT_EQ(insert->table, "t");
    ASSERT_EQ(insert->rows.size(), 2u);
    EXPECT_EQ(insert->rows[0].size(), 2u);
    EXPECT_EQ(insert->rows[1].size(), 2u);
}

TEST(ParserInsertTest, RowsMayHaveDifferentWidths) {
    // The parser checks syntax only; matching the table's column count is the
    // planner's job (and it needs the catalog to do it).
    EXPECT_EQ(sexp("INSERT INTO t VALUES (1), (1, 2)"), "(insert t (row 1) (row 1 2))");
}

TEST(ParserInsertTest, QuotedTableName) {
    EXPECT_EQ(sexp("INSERT INTO \"my table\" VALUES (1)"), "(insert my table (row 1))");
}

TEST(ParserInsertTest, MissingInto) {
    EXPECT_EQ(errorOf("INSERT t VALUES (1)"), "1:8: expected 'INTO' but found 't'");
}

TEST(ParserInsertTest, MissingTable) {
    EXPECT_EQ(errorOf("INSERT INTO"), "1:12: expected table name but found end of input");
}

TEST(ParserInsertTest, MissingValues) {
    EXPECT_EQ(errorOf("INSERT INTO t"), "1:14: expected 'VALUES' but found end of input");
    EXPECT_EQ(errorOf("INSERT INTO t (1)"),
              "1:15: INSERT with a column list is not supported; give a value for every column, "
              "in table order");
}

TEST(ParserInsertTest, ColumnListIsNotSupported) {
    EXPECT_EQ(errorOf("INSERT INTO t (a, b) VALUES (1, 2)"),
              "1:15: INSERT with a column list is not supported; give a value for every column, "
              "in table order");
}

TEST(ParserInsertTest, InsertSelectIsNotSupported) {
    EXPECT_EQ(errorOf("INSERT INTO t SELECT * FROM u"), "1:15: INSERT ... SELECT is not supported");
}

TEST(ParserInsertTest, EmptyRow) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES ()"), "1:23: expected an expression but found ')'");
}

TEST(ParserInsertTest, UnclosedRow) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES (1, 2"), "1:27: expected ',' or ')' but found end of input");
}

TEST(ParserInsertTest, MissingValueAfterComma) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES (1,)"), "1:25: expected an expression but found ')'");
}

TEST(ParserInsertTest, MissingRowAfterComma) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES (1),"),
              "1:26: expected '(' but found end of input");
}

TEST(ParserInsertTest, ValuesNotParenthesised) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES 1, 2"), "1:22: expected '(' but found number '1'");
}

TEST(ParserInsertTest, NullIsNotSupported) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES (NULL)"), "1:23: NULL is not supported");
}

TEST(ParserInsertTest, TrailingTokens) {
    EXPECT_EQ(errorOf("INSERT INTO t VALUES (1) WHERE a = 1"),
              "1:26: expected end of statement but found 'WHERE'");
}

// ---- UPDATE ---------------------------------------------------------------

TEST(ParserUpdateTest, SingleAssignment) {
    EXPECT_EQ(sexp("UPDATE users SET name = 'bob'"), "(update users (set name 'bob'))");
}

TEST(ParserUpdateTest, MultipleAssignments) {
    EXPECT_EQ(sexp("UPDATE t SET a = 1, b = 'x', c = TRUE"),
              "(update t (set a 1) (set b 'x') (set c true))");
}

TEST(ParserUpdateTest, AssignmentFromExpression) {
    EXPECT_EQ(sexp("UPDATE accounts SET balance = balance * 1.1 + 5"),
              "(update accounts (set balance (+ (* balance 1.1) 5)))");
}

TEST(ParserUpdateTest, WithWhere) {
    EXPECT_EQ(sexp("UPDATE t SET a = a + 1 WHERE id = 7 AND active"),
              "(update t (set a (+ a 1)) (where (and (= id 7) active)))");
}

TEST(ParserUpdateTest, EqualsInSetIsAssignmentButInValueIsComparison) {
    EXPECT_EQ(sexp("UPDATE t SET flag = a = b"), "(update t (set flag (= a b)))");
}

TEST(ParserUpdateTest, KeywordsAreCaseInsensitive) {
    EXPECT_EQ(sexp("update t set a = 1 where b = 2"),
              "(update t (set a 1) (where (= b 2)))");
}

TEST(ParserUpdateTest, ShapeOfTheAst) {
    auto result = parse("UPDATE t SET a = 1,\n  b = 2 WHERE c = 3");
    const auto* update = as<UpdateStatement>(result);
    ASSERT_NE(update, nullptr);
    EXPECT_EQ(update->table, "t");
    ASSERT_EQ(update->assignments.size(), 2u);
    EXPECT_EQ(update->assignments[0].column, "a");
    EXPECT_EQ(update->assignments[0].pos, (SourcePos{1, 14}));
    EXPECT_EQ(update->assignments[1].column, "b");
    EXPECT_EQ(update->assignments[1].pos, (SourcePos{2, 3}));
    ASSERT_NE(update->where, nullptr);
}

TEST(ParserUpdateTest, NoWhereLeavesItNull) {
    auto result = parse("UPDATE t SET a = 1");
    EXPECT_EQ(as<UpdateStatement>(result)->where, nullptr);
}

TEST(ParserUpdateTest, MissingSet) {
    EXPECT_EQ(errorOf("UPDATE t a = 1"), "1:10: expected 'SET' but found 'a'");
    EXPECT_EQ(errorOf("UPDATE t"), "1:9: expected 'SET' but found end of input");
}

TEST(ParserUpdateTest, MissingTable) {
    EXPECT_EQ(errorOf("UPDATE SET a = 1"),
              "1:8: expected table name but found 'SET' (a reserved word; quote it to use it as a name)");
}

TEST(ParserUpdateTest, EmptySet) {
    EXPECT_EQ(errorOf("UPDATE t SET"), "1:13: expected column name but found end of input");
    EXPECT_EQ(errorOf("UPDATE t SET WHERE a = 1"),
              "1:14: expected column name but found 'WHERE' (a reserved word; quote it to use it as a name)");
}

TEST(ParserUpdateTest, MissingEquals) {
    EXPECT_EQ(errorOf("UPDATE t SET a 1"), "1:16: expected '=' but found number '1'");
    EXPECT_EQ(errorOf("UPDATE t SET a"), "1:15: expected '=' but found end of input");
}

TEST(ParserUpdateTest, WrongOperatorInSet) {
    EXPECT_EQ(errorOf("UPDATE t SET a < 1"), "1:16: expected '=' but found '<'");
}

TEST(ParserUpdateTest, MissingValue) {
    EXPECT_EQ(errorOf("UPDATE t SET a ="), "1:17: expected an expression but found end of input");
}

TEST(ParserUpdateTest, TrailingCommaInSet) {
    EXPECT_EQ(errorOf("UPDATE t SET a = 1, WHERE b = 2"),
              "1:21: expected column name but found 'WHERE' (a reserved word; quote it to use it as a name)");
}

TEST(ParserUpdateTest, QualifiedTargetColumnIsNotSupported) {
    EXPECT_EQ(errorOf("UPDATE t SET t.a = 1"), "1:15: expected '=' but found '.'");
}

TEST(ParserUpdateTest, EmptyWhere) {
    EXPECT_EQ(errorOf("UPDATE t SET a = 1 WHERE"),
              "1:25: expected an expression but found end of input");
}

TEST(ParserUpdateTest, JoinInUpdateIsRejected) {
    EXPECT_EQ(errorOf("UPDATE t JOIN u ON t.i = u.i SET a = 1"), "1:10: expected 'SET' but found 'JOIN'");
}

// ---- DELETE ---------------------------------------------------------------

TEST(ParserDeleteTest, WithoutWhere) {
    EXPECT_EQ(sexp("DELETE FROM users"), "(delete users)");
}

TEST(ParserDeleteTest, WithWhere) {
    EXPECT_EQ(sexp("DELETE FROM users WHERE id = 3 OR name = 'x'"),
              "(delete users (where (or (= id 3) (= name 'x'))))");
}

TEST(ParserDeleteTest, KeywordsAreCaseInsensitive) {
    EXPECT_EQ(sexp("delete from t where a > 1;"), "(delete t (where (> a 1)))");
}

TEST(ParserDeleteTest, ShapeOfTheAst) {
    auto result = parse("DELETE FROM t WHERE a = 1");
    const auto* del = as<DeleteStatement>(result);
    ASSERT_NE(del, nullptr);
    EXPECT_EQ(del->table, "t");
    ASSERT_NE(del->where, nullptr);

    auto all = parse("DELETE FROM t");
    EXPECT_EQ(as<DeleteStatement>(all)->where, nullptr);
}

TEST(ParserDeleteTest, MissingFrom) {
    EXPECT_EQ(errorOf("DELETE t"), "1:8: expected 'FROM' but found 't'");
    EXPECT_EQ(errorOf("DELETE"), "1:7: expected 'FROM' but found end of input");
}

TEST(ParserDeleteTest, MissingTable) {
    EXPECT_EQ(errorOf("DELETE FROM"), "1:12: expected table name but found end of input");
    EXPECT_EQ(errorOf("DELETE FROM WHERE a = 1"),
              "1:13: expected table name but found 'WHERE' (a reserved word; quote it to use it as a name)");
}

TEST(ParserDeleteTest, EmptyWhere) {
    EXPECT_EQ(errorOf("DELETE FROM t WHERE"), "1:20: expected an expression but found end of input");
}

TEST(ParserDeleteTest, TableAliasIsNotSupported) {
    EXPECT_EQ(errorOf("DELETE FROM t x WHERE x.a = 1"),
              "1:15: expected end of statement but found 'x'");
}

TEST(ParserDeleteTest, DeleteStarIsRejected) {
    EXPECT_EQ(errorOf("DELETE * FROM t"), "1:8: expected 'FROM' but found '*'");
}

TEST(ParserDeleteTest, UnsupportedTrailingClause) {
    EXPECT_EQ(errorOf("DELETE FROM t WHERE a = 1 LIMIT 1"), "1:27: LIMIT is not supported");
}

} // namespace

namespace {

// ---- table name positions (the planner reports errors at these) --------------

TEST(ParserTablePosTest, EveryStatementRecordsWhereItsTableNameBegins) {
    auto insert = parse("INSERT INTO users VALUES (1)");
    ASSERT_NE(as<InsertStatement>(insert), nullptr);
    EXPECT_EQ(as<InsertStatement>(insert)->table_pos, (SourcePos{1, 13}));

    auto update = parse("UPDATE users SET a = 1");
    ASSERT_NE(as<UpdateStatement>(update), nullptr);
    EXPECT_EQ(as<UpdateStatement>(update)->table_pos, (SourcePos{1, 8}));

    auto del = parse("DELETE FROM users");
    ASSERT_NE(as<DeleteStatement>(del), nullptr);
    EXPECT_EQ(as<DeleteStatement>(del)->table_pos, (SourcePos{1, 13}));

    auto create = parse("CREATE TABLE IF NOT EXISTS users (a INT)");
    ASSERT_NE(as<CreateTableStatement>(create), nullptr);
    EXPECT_EQ(as<CreateTableStatement>(create)->table_pos, (SourcePos{1, 28}));

    auto drop = parse("DROP TABLE IF EXISTS users");
    ASSERT_NE(as<DropTableStatement>(drop), nullptr);
    EXPECT_EQ(as<DropTableStatement>(drop)->table_pos, (SourcePos{1, 22}));
}

TEST(ParserTablePosTest, PositionsTrackLines) {
    auto del = parse("DELETE\nFROM\n   users");
    ASSERT_NE(as<DeleteStatement>(del), nullptr);
    EXPECT_EQ(as<DeleteStatement>(del)->table_pos, (SourcePos{3, 4}));
}

} // namespace
