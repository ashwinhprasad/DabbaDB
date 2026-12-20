// tests/parser/error_test.cpp -- cross-cutting behaviour of parse(): what counts as one
// statement, error positions, and robustness against hostile input.
#include <gtest/gtest.h>
#include "parser/parser.h"
#include "parser_test_util.h"

#include <string>

using namespace parser;
using parser_test::errorOf;
using parser_test::sexp;

namespace {

TEST(ParserErrorTest, EmptyInput) {
    EXPECT_EQ(errorOf(""), "1:1: expected a statement but found end of input");
    EXPECT_EQ(errorOf("   \n\t "), "2:3: expected a statement but found end of input");
}

TEST(ParserErrorTest, OnlyAComment) {
    EXPECT_EQ(errorOf("-- nothing here"), "1:16: expected a statement but found end of input");
    EXPECT_EQ(errorOf("/* nothing */"), "1:14: expected a statement but found end of input");
}

TEST(ParserErrorTest, OnlyASemicolon) {
    EXPECT_EQ(errorOf(";"),
              "1:1: expected a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP) but found ';'");
}

TEST(ParserErrorTest, NotAStatement) {
    EXPECT_EQ(errorOf("FROM t"),
              "1:1: expected a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP) but found 'FROM'");
    EXPECT_EQ(errorOf("hello world"),
              "1:1: expected a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP) but found 'hello'");
    EXPECT_EQ(errorOf("42"),
              "1:1: expected a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP) but found number '42'");
    EXPECT_EQ(errorOf("'select'"),
              "1:1: expected a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP) but found string literal");
}

TEST(ParserErrorTest, UnsupportedStatementKeyword) {
    EXPECT_EQ(errorOf("UNION SELECT 1 FROM t"), "1:1: UNION is not supported");
}

TEST(ParserErrorTest, QuotedKeywordIsNotAStatement) {
    EXPECT_NE(errorOf("\"select\" a FROM t"), "OK");
}

TEST(ParserErrorTest, TwoStatementsAreRejected) {
    EXPECT_EQ(errorOf("SELECT a FROM t; SELECT b FROM u"),
              "1:18: expected end of input after ';' (only one statement is allowed)");
    EXPECT_EQ(errorOf("DROP TABLE a; DROP TABLE b;"),
              "1:15: expected end of input after ';' (only one statement is allowed)");
}

TEST(ParserErrorTest, DoubleSemicolonIsRejected) {
    EXPECT_EQ(errorOf("DROP TABLE a;;"),
              "1:14: expected end of input after ';' (only one statement is allowed)");
}

TEST(ParserErrorTest, SemicolonInsideAStringIsFine) {
    EXPECT_EQ(sexp("DELETE FROM t WHERE a = ';'"), "(delete t (where (= a ';')))");
}

TEST(ParserErrorTest, SemicolonBeforeTrailingCommentIsFine) {
    EXPECT_EQ(sexp("DROP TABLE a; -- bye"), "(drop-table a)");
}

TEST(ParserErrorTest, LexErrorsAreReportedWithPosition) {
    EXPECT_EQ(errorOf("SELECT a FROM t WHERE a = 'oops"), "1:27: unterminated string literal");
    EXPECT_EQ(errorOf("SELECT a\nFROM t\nWHERE a ~ 1"), "3:9: unexpected character '~'");
}

TEST(ParserErrorTest, ErrorPositionsAcrossLines) {
    EXPECT_EQ(errorOf("SELECT a,\n       b\nFROM\n"), "4:1: expected table name but found end of input");
    EXPECT_EQ(errorOf("SELECT a\nFROM t\nWHERE a = = 1"), "3:11: expected an expression but found '='");
}

TEST(ParserErrorTest, ErrorToString) {
    ParseError error{"boom", SourcePos{3, 14}};
    EXPECT_EQ(error.toString(), "3:14: boom");
}

TEST(ParserErrorTest, ParseResultAccessors) {
    ParseResult<int> ok = 5;
    EXPECT_TRUE(ok.isOk());
    EXPECT_FALSE(ok.isErr());
    EXPECT_EQ(ok.value(), 5);

    ParseResult<int> err = ParseError{"bad", SourcePos{1, 2}};
    EXPECT_TRUE(err.isErr());
    EXPECT_EQ(err.error().message, "bad");
    EXPECT_EQ(err.error().pos, (SourcePos{1, 2}));

    auto done = ParseResult<void>::ok();
    EXPECT_TRUE(done.isOk());
    auto failed = ParseResult<void>::err(ParseError{"x", {}});
    EXPECT_TRUE(failed.isErr());
}

TEST(ParserErrorTest, ReservedWordsCannotBeBareNames) {
    EXPECT_NE(errorOf("SELECT a FROM order"), "OK");
    EXPECT_NE(errorOf("CREATE TABLE t (from INT)"), "OK");
    EXPECT_NE(errorOf("UPDATE t SET where = 1"), "OK");
    EXPECT_EQ(sexp("UPDATE t SET \"where\" = 1"), "(update t (set where 1))");
}

TEST(ParserErrorTest, NonKeywordTypeNamesAreOrdinaryIdentifiers) {
    EXPECT_EQ(sexp("SELECT int, varchar, text FROM double"),
              "(select (items int varchar text) (from double))");
}

TEST(ParserErrorTest, NeverCrashesOnGarbage) {
    const char* inputs[] = {
        "((((", "))))", ",,,,", "SELECT SELECT SELECT", "SELECT * FROM FROM",
        "INSERT INTO INSERT INTO", "UPDATE UPDATE", "'", "\"", "/*", "--", "1e", "1.",
        ".", "..", "t..a", "SELECT t. FROM t", "SELECT .a FROM t", "SELECT a..b FROM t",
        "CREATE TABLE t (((", "INSERT INTO t VALUES ((((", "SELECT a FROM t WHERE (((a",
        "\xff\xfe", "\x01\x02",
    };
    for (const char* input : inputs) {
        auto result = parse(input);
        EXPECT_TRUE(result.isErr()) << "unexpectedly parsed: " << input;
    }
}

TEST(ParserErrorTest, EmbeddedNulByteIsRejected) {
    std::string sql = "SELECT a FROM t";
    sql.push_back('\0');
    EXPECT_NE(errorOf(sql), "OK");
}

TEST(ParserErrorTest, VeryLongInputWithoutNestingParses) {
    std::string sql = "SELECT a";
    for (int i = 0; i < 5000; ++i) {
        sql += ", a";
    }
    sql += " FROM t";
    EXPECT_NE(sexp(sql).find("(from t)"), std::string::npos);
}

TEST(ParserErrorTest, VeryLongOrChainIsRejectedNotCrashed) {
    std::string sql = "SELECT a FROM t WHERE a";
    for (int i = 0; i < 50000; ++i) {
        sql += " OR a";
    }
    EXPECT_NE(errorOf(sql).find("too complex"), std::string::npos);
}

TEST(ParserErrorTest, ManyInsertRowsParse) {
    std::string sql = "INSERT INTO t VALUES (0)";
    for (int i = 1; i < 5000; ++i) {
        sql += ", (" + std::to_string(i) + ")";
    }
    auto result = parse(sql);
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(std::get<InsertStatement>(result.value()).rows.size(), 5000u);
}

TEST(ParserErrorTest, DeeplyNestedWhereIsRejectedNotCrashed) {
    std::string sql = "SELECT a FROM t WHERE " + std::string(50000, '(') + "a" + std::string(50000, ')');
    EXPECT_NE(errorOf(sql).find("nested too deeply"), std::string::npos);
}

} // namespace
