// tests/parser/ddl_test.cpp -- CREATE TABLE and DROP TABLE.
#include <gtest/gtest.h>
#include "access_method/schema/column.h"
#include "parser/ast.h"
#include "parser/parser.h"
#include "parser_test_util.h"

#include <string>

using namespace parser;
using access_method::ColumnType;
using parser_test::as;
using parser_test::errorOf;
using parser_test::sexp;

namespace {

// ---- CREATE TABLE ---------------------------------------------------------

TEST(ParserCreateTest, AllColumnTypes) {
    EXPECT_EQ(sexp("CREATE TABLE t (a INT, b BIGINT, c DOUBLE, d BOOLEAN, e CHAR(8), f VARCHAR(32))"),
              "(create-table t (a INT32) (b INT64) (c DOUBLE) (d BOOLEAN) (e CHAR 8) (f VARCHAR 32))");
}

TEST(ParserCreateTest, TypeAliases) {
    EXPECT_EQ(sexp("CREATE TABLE t (a INTEGER, b INT32, c INT64, d FLOAT, e REAL, f BOOL)"),
              "(create-table t (a INT32) (b INT32) (c INT64) (d DOUBLE) (e DOUBLE) (f BOOLEAN))");
}

TEST(ParserCreateTest, TypeNamesAreCaseInsensitive) {
    EXPECT_EQ(sexp("create table t (a int, b Varchar(4), c bigInt)"),
              "(create-table t (a INT32) (b VARCHAR 4) (c INT64))");
}

TEST(ParserCreateTest, ColumnsMatchTheStorageEngineType) {
    auto result = parse("CREATE TABLE users (id INT, name VARCHAR(32), code CHAR(8))");
    const auto* create = as<CreateTableStatement>(result);
    ASSERT_NE(create, nullptr);
    EXPECT_EQ(create->table, "users");
    EXPECT_FALSE(create->if_not_exists);
    ASSERT_EQ(create->columns.size(), 3u);

    EXPECT_EQ(create->columns[0].name, "id");
    EXPECT_EQ(create->columns[0].type, ColumnType::INT32);
    EXPECT_EQ(create->columns[0].length, 0u);

    EXPECT_EQ(create->columns[1].name, "name");
    EXPECT_EQ(create->columns[1].type, ColumnType::VARCHAR);
    EXPECT_EQ(create->columns[1].length, 32u);

    EXPECT_EQ(create->columns[2].type, ColumnType::CHAR);
    EXPECT_EQ(create->columns[2].length, 8u);
}

TEST(ParserCreateTest, IfNotExists) {
    EXPECT_EQ(sexp("CREATE TABLE IF NOT EXISTS t (a INT)"),
              "(create-table if-not-exists t (a INT32))");

    auto result = parse("create table if not exists t (a int)");
    ASSERT_NE(as<CreateTableStatement>(result), nullptr);
    EXPECT_TRUE(as<CreateTableStatement>(result)->if_not_exists);
}

TEST(ParserCreateTest, SingleColumn) {
    EXPECT_EQ(sexp("CREATE TABLE t (a INT);"), "(create-table t (a INT32))");
}

TEST(ParserCreateTest, MultiLineDefinition) {
    EXPECT_EQ(sexp("CREATE TABLE users (\n  id INT, -- key\n  name VARCHAR(32)\n)\n"),
              "(create-table users (id INT32) (name VARCHAR 32))");
}

TEST(ParserCreateTest, QuotedNamesMayBeKeywords) {
    EXPECT_EQ(sexp("CREATE TABLE \"table\" (\"select\" INT, \"my col\" CHAR(2))"),
              "(create-table table (select INT32) (my col CHAR 2))");
}

TEST(ParserCreateTest, ColumnNamedLikeATypeIsFine) {
    EXPECT_EQ(sexp("CREATE TABLE t (int INT, char CHAR(1))"),
              "(create-table t (int INT32) (char CHAR 1))");
}

TEST(ParserCreateTest, ColumnNamesKeepTheirCase) {
    EXPECT_EQ(sexp("CREATE TABLE Users (Id INT, UserName VARCHAR(8))"),
              "(create-table Users (Id INT32) (UserName VARCHAR 8))");
}

TEST(ParserCreateTest, LargestLength) {
    EXPECT_EQ(sexp("CREATE TABLE t (a CHAR(4294967295))"), "(create-table t (a CHAR 4294967295))");
}

TEST(ParserCreateTest, DuplicateColumnsAreNotTheParsersConcern) {
    EXPECT_EQ(sexp("CREATE TABLE t (a INT, a INT)"), "(create-table t (a INT32) (a INT32))");
}

TEST(ParserCreateTest, MissingTableKeyword) {
    EXPECT_EQ(errorOf("CREATE t (a INT)"), "1:8: only CREATE TABLE is supported");
    EXPECT_EQ(errorOf("CREATE INDEX i ON t (a)"), "1:8: only CREATE TABLE is supported");
    EXPECT_EQ(errorOf("CREATE"), "1:7: only CREATE TABLE is supported");
}

TEST(ParserCreateTest, MissingName) {
    EXPECT_EQ(errorOf("CREATE TABLE (a INT)"), "1:14: expected table name but found '('");
    EXPECT_EQ(errorOf("CREATE TABLE"), "1:13: expected table name but found end of input");
}

TEST(ParserCreateTest, MalformedIfNotExists) {
    EXPECT_EQ(errorOf("CREATE TABLE IF t (a INT)"), "1:17: expected 'NOT' but found 't'");
    EXPECT_EQ(errorOf("CREATE TABLE IF NOT t (a INT)"), "1:21: expected 'EXISTS' but found 't'");
    EXPECT_EQ(errorOf("CREATE TABLE IF EXISTS t (a INT)"), "1:17: expected 'NOT' but found 'EXISTS'");
}

TEST(ParserCreateTest, MissingColumnList) {
    EXPECT_EQ(errorOf("CREATE TABLE t"), "1:15: expected '(' but found end of input");
    EXPECT_EQ(errorOf("CREATE TABLE t a INT"), "1:16: expected '(' but found 'a'");
}

TEST(ParserCreateTest, EmptyColumnList) {
    EXPECT_EQ(errorOf("CREATE TABLE t ()"), "1:17: expected column name but found ')'");
}

TEST(ParserCreateTest, UnclosedColumnList) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT"), "1:22: expected ',' or ')' but found end of input");
}

TEST(ParserCreateTest, TrailingCommaInColumnList) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT,)"), "1:23: expected column name but found ')'");
}

TEST(ParserCreateTest, MissingColumnType) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a)"), "1:18: expected a column type but found ')'");
    EXPECT_EQ(errorOf("CREATE TABLE t (a, b INT)"), "1:18: expected a column type but found ','");
}

TEST(ParserCreateTest, UnknownType) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a TEXT)"),
              "1:19: unknown column type 'TEXT' (expected INT, BIGINT, DOUBLE, BOOLEAN, CHAR(n) or "
              "VARCHAR(n))");
}

TEST(ParserCreateTest, QuotedTypeNameIsNotAType) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a \"INT\")"), "1:19: expected a column type but found 'INT'");
}

TEST(ParserCreateTest, ReservedWordAsType) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a TABLE)"), "1:19: expected a column type but found 'TABLE'");
}

TEST(ParserCreateTest, CharRequiresALength) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR)"), "1:23: CHAR requires a length, e.g. CHAR(32)");
    EXPECT_EQ(errorOf("CREATE TABLE t (a VARCHAR, b INT)"),
              "1:26: VARCHAR requires a length, e.g. VARCHAR(32)");
}

TEST(ParserCreateTest, BadLength) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(0))"),
              "1:24: invalid length 0 for CHAR: must be between 1 and 4294967295");
    EXPECT_EQ(errorOf("CREATE TABLE t (a VARCHAR(4294967296))"),
              "1:27: invalid length 4294967296 for VARCHAR: must be between 1 and 4294967295");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(99999999999999999999999))"),
              "1:24: invalid length 99999999999999999999999 for CHAR: must be between 1 and 4294967295");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(-1))"), "1:24: expected a length but found '-'");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(1.5))"), "1:24: expected a length but found number '1.5'");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(x))"), "1:24: expected a length but found 'x'");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR())"), "1:24: expected a length but found ')'");
}

TEST(ParserCreateTest, UnclosedLength) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(8, b INT)"), "1:25: expected ')' but found ','");
    EXPECT_EQ(errorOf("CREATE TABLE t (a CHAR(8"), "1:25: expected ')' but found end of input");
}

TEST(ParserCreateTest, LengthOnATypeThatTakesNone) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT(11))"), "1:22: INT does not take a length");
    EXPECT_EQ(errorOf("CREATE TABLE t (a DOUBLE(10))"), "1:25: DOUBLE does not take a length");
}

TEST(ParserCreateTest, ConstraintsAreNotSupported) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT PRIMARY KEY)"),
              "1:23: column constraints (found 'PRIMARY') are not supported");
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT NOT NULL)"),
              "1:23: column constraints (found 'NOT') are not supported");
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT NULL)"),
              "1:23: column constraints (found 'NULL') are not supported");
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT DEFAULT 5)"),
              "1:23: column constraints (found 'DEFAULT') are not supported");
}

TEST(ParserCreateTest, TableLevelConstraintIsNotAColumn) {
    // `PRIMARY` reads as a column name, so the failure is reported at its "type".
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT, PRIMARY KEY (a))"),
              "1:32: unknown column type 'KEY' (expected INT, BIGINT, DOUBLE, BOOLEAN, CHAR(n) or "
              "VARCHAR(n))");
}

TEST(ParserCreateTest, CreateAsSelectIsNotSupported) {
    EXPECT_EQ(errorOf("CREATE TABLE t AS SELECT * FROM u"), "1:16: expected '(' but found 'AS'");
}

TEST(ParserCreateTest, TrailingTokens) {
    EXPECT_EQ(errorOf("CREATE TABLE t (a INT) WITHOUT ROWID"),
              "1:24: expected end of statement but found 'WITHOUT'");
}

// ---- DROP TABLE -----------------------------------------------------------

TEST(ParserDropTest, Simple) {
    EXPECT_EQ(sexp("DROP TABLE users"), "(drop-table users)");
}

TEST(ParserDropTest, IfExists) {
    EXPECT_EQ(sexp("DROP TABLE IF EXISTS users"), "(drop-table if-exists users)");
}

TEST(ParserDropTest, KeywordsAreCaseInsensitive) {
    EXPECT_EQ(sexp("drop table if exists Users;"), "(drop-table if-exists Users)");
}

TEST(ParserDropTest, ShapeOfTheAst) {
    auto plain = parse("DROP TABLE t");
    const auto* drop = as<DropTableStatement>(plain);
    ASSERT_NE(drop, nullptr);
    EXPECT_EQ(drop->table, "t");
    EXPECT_FALSE(drop->if_exists);

    auto guarded = parse("DROP TABLE IF EXISTS t");
    EXPECT_TRUE(as<DropTableStatement>(guarded)->if_exists);
}

TEST(ParserDropTest, TableNamedIf) {
    EXPECT_EQ(sexp("DROP TABLE \"if\""), "(drop-table if)");
}

TEST(ParserDropTest, MissingTableKeyword) {
    EXPECT_EQ(errorOf("DROP users"), "1:6: only DROP TABLE is supported");
    EXPECT_EQ(errorOf("DROP INDEX i"), "1:6: only DROP TABLE is supported");
    EXPECT_EQ(errorOf("DROP"), "1:5: only DROP TABLE is supported");
}

TEST(ParserDropTest, MissingName) {
    EXPECT_EQ(errorOf("DROP TABLE"), "1:11: expected table name but found end of input");
    EXPECT_EQ(errorOf("DROP TABLE IF EXISTS"), "1:21: expected table name but found end of input");
}

TEST(ParserDropTest, MalformedIfExists) {
    EXPECT_EQ(errorOf("DROP TABLE IF users"), "1:15: expected 'EXISTS' but found 'users'");
    EXPECT_EQ(errorOf("DROP TABLE IF NOT EXISTS users"), "1:15: expected 'EXISTS' but found 'NOT'");
}

TEST(ParserDropTest, MultipleTablesAreNotSupported) {
    EXPECT_EQ(errorOf("DROP TABLE a, b"), "1:13: expected end of statement but found ','");
}

TEST(ParserDropTest, CascadeIsNotSupported) {
    EXPECT_EQ(errorOf("DROP TABLE t CASCADE"), "1:14: expected end of statement but found 'CASCADE'");
}

} // namespace

// ---- transaction control ----------------------------------------------------

namespace {

TEST(ParserTransactionTest, BeginCommitEndRollbackInEveryForm) {
    EXPECT_EQ(sexp("BEGIN"), "(begin)");
    EXPECT_EQ(sexp("BEGIN TRANSACTION"), "(begin)");
    EXPECT_EQ(sexp("begin transaction;"), "(begin)");
    EXPECT_EQ(sexp("COMMIT"), "(commit)");
    EXPECT_EQ(sexp("COMMIT TRANSACTION"), "(commit)");
    EXPECT_EQ(sexp("END"), "(commit)");
    EXPECT_EQ(sexp("END TRANSACTION"), "(commit)");
    EXPECT_EQ(sexp("ROLLBACK"), "(rollback)");
    EXPECT_EQ(sexp("rollback transaction"), "(rollback)");
}

TEST(ParserTransactionTest, ProducesTheTransactionStatementNode) {
    auto result = parse("END TRANSACTION");
    const auto* statement = as<TransactionStatement>(result);
    ASSERT_NE(statement, nullptr);
    EXPECT_EQ(statement->action, TransactionStatement::Action::Commit);
}

TEST(ParserTransactionTest, TrailingTokensAreRejected) {
    EXPECT_NE(errorOf("BEGIN TRANSACTION foo"), "OK");
    EXPECT_NE(errorOf("COMMIT WORK NOW"), "OK");
    EXPECT_NE(errorOf("ROLLBACK TO x"), "OK");
}

} // namespace
