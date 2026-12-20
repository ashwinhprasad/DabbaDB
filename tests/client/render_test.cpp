// tests/client/render_test.cpp
#include <gtest/gtest.h>

#include "client/render.h"

using namespace client;

namespace {

Column num(const std::string& name) { return Column{name, "INT32", 0, true}; }
Column text(const std::string& name) { return Column{name, "VARCHAR", 20, false}; }

} // namespace

TEST(RenderTable, AlignsNumbersRightAndTextLeft) {
    std::string out = renderTable({num("id"), text("name")}, {{"1", "Alice"}, {"20", "Bob"}});
    EXPECT_EQ(out,
              " id | name\n"
              "----+-------\n"
              "  1 | Alice\n"
              " 20 | Bob\n");
}

TEST(RenderTable, ColumnWidthFollowsTheWidestCell) {
    std::string out = renderTable({text("n")}, {{"abcdef"}});
    EXPECT_EQ(out,
              "   n\n"
              "--------\n"
              " abcdef\n");
}

TEST(RenderTable, HeaderIsCentred) {
    std::string out = renderTable({text("ab")}, {{"abcdefg"}});
    EXPECT_EQ(out.substr(0, out.find('\n')), "   ab");
}

TEST(RenderTable, ZeroRowsStillShowsTheHeader) {
    std::string out = renderTable({num("id"), text("name")}, {});
    EXPECT_EQ(out,
              " id | name\n"
              "----+------\n");
}

TEST(RenderTable, MeasuresCharactersNotBytes) {
    std::string out = renderTable({text("c"), text("d")}, {{"é", "x"}, {"ab", "y"}});
    EXPECT_EQ(out,
              " c  | d\n"
              "----+---\n"
              " é  | x\n"
              " ab | y\n");
}

TEST(RenderTable, NewlinesStayOnOneLine) {
    std::string out = renderTable({text("v")}, {{"a\nb\tc"}});
    EXPECT_NE(out.find("a\\nb\\tc"), std::string::npos);
}

TEST(RenderResult, SelectHasRowCountFooter) {
    ResultSet result;
    result.command_tag = "SELECT";
    result.columns     = {num("id")};
    result.rows        = {{"1"}, {"2"}};
    result.elapsed_ms  = 1.234;
    std::string out    = renderResult(result);
    EXPECT_NE(out.find("(2 rows) (1.23 ms)"), std::string::npos) << out;
}

TEST(RenderResult, SingularRow) {
    ResultSet result;
    result.command_tag = "SELECT";
    result.columns     = {num("id")};
    result.rows        = {{"1"}};
    EXPECT_NE(renderResult(result).find("(1 row)"), std::string::npos);
}

TEST(RenderResult, TruncatedSelectSaysHowManyWereShown) {
    ResultSet result;
    result.command_tag = "SELECT";
    result.columns     = {num("id")};
    result.rows        = {{"1"}, {"2"}};
    result.total_rows  = 9;
    result.truncated   = true;
    EXPECT_NE(renderResult(result).find("showing the first 2 rows of 9"), std::string::npos);
}

TEST(RenderResult, DmlShowsAffectedRows) {
    ResultSet result;
    result.command_tag   = "INSERT";
    result.rows_affected = 3;
    result.elapsed_ms    = 0.5;
    EXPECT_EQ(renderResult(result), "INSERT 3 (0.50 ms)\n");
}

TEST(RenderResult, DdlShowsJustTheTag) {
    ResultSet result;
    result.command_tag = "CREATE TABLE";
    result.elapsed_ms  = 12.34;
    EXPECT_EQ(renderResult(result), "CREATE TABLE (12.3 ms)\n");
}

TEST(RenderResult, WarningIsAppended) {
    ResultSet result;
    result.command_tag = "DELETE";
    result.warning     = "disk full";
    EXPECT_NE(renderResult(result).find("Warning: disk full"), std::string::npos);
}

TEST(RenderError, PointsACaretAtTheColumn) {
    StatementError error;
    error.stage        = "parse";
    error.code         = "ParseError";
    error.message      = "expected FROM";
    error.has_position = true;
    error.line         = 1;
    error.column       = 10;
    EXPECT_EQ(renderError(error, "SELECT * FORM t"),
              "Error (parse): expected FROM\n"
              "LINE 1: SELECT * FORM t\n"
              "                 ^\n");
}

TEST(RenderError, UsesTheRightLineOfAMultiLineStatement) {
    StatementError error;
    error.stage        = "bind";
    error.code         = "TableNotFound";
    error.message      = "no table 'x'";
    error.has_position = true;
    error.line         = 2;
    error.column       = 6;
    std::string out    = renderError(error, "SELECT *\nFROM x");
    EXPECT_NE(out.find("LINE 2: FROM x\n"), std::string::npos) << out;
    EXPECT_NE(out.find("[TableNotFound]"), std::string::npos);
}

TEST(RenderError, WithoutAPositionHasNoCaret) {
    StatementError error;
    error.stage   = "execute";
    error.code    = "BufferPoolFull";
    error.message = "all frames pinned";
    EXPECT_EQ(renderError(error, "SELECT 1"),
              "Error (execute): all frames pinned [BufferPoolFull]\n");
}

TEST(RenderError, PositionPastTheEndOfTheLineDoesNotCrash) {
    StatementError error;
    error.stage        = "parse";
    error.message      = "unexpected end of input";
    error.has_position = true;
    error.line         = 1;
    error.column       = 99;
    EXPECT_NO_THROW(renderError(error, "SELECT"));
}

TEST(RenderTableList, ListsTablesAndColumns) {
    TableDescription t{"customers", {{"id", "INT32", 0, true}, {"name", "VARCHAR", 20, false}}};
    EXPECT_EQ(renderTableList({t}), "customers (id INT32, name VARCHAR(20))\n");
    EXPECT_EQ(renderTableList({}), "No tables.\n");
}

TEST(RenderTableDescription, ShowsColumnsAndTypes) {
    TableDescription t{"t", {{"id", "INT32", 0, true}, {"name", "VARCHAR", 20, false}}};
    EXPECT_EQ(renderTableDescription(t),
              "Table \"t\"\n"
              " column |    type\n"
              "--------+-------------\n"
              " id     | INT32\n"
              " name   | VARCHAR(20)\n");
}

TEST(FormatDuration, ShrinksPrecisionAsTheNumberGrows) {
    EXPECT_EQ(formatDuration(0.123), "0.12 ms");
    EXPECT_EQ(formatDuration(12.34), "12.3 ms");
    EXPECT_EQ(formatDuration(123.4), "123 ms");
    EXPECT_EQ(formatDuration(1234), "1.23 s");
}
