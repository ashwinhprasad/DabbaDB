// tests/client/statement_splitter_test.cpp
#include <gtest/gtest.h>

#include "client/statement_splitter.h"

using client::splitStatements;

TEST(StatementSplitter, OneCompleteStatement) {
    auto split = splitStatements("SELECT 1;");
    ASSERT_EQ(split.statements.size(), 1u);
    EXPECT_EQ(split.statements[0], "SELECT 1;");
    EXPECT_FALSE(split.pending);
}

TEST(StatementSplitter, SeveralStatementsOnOneLine) {
    auto split = splitStatements("SELECT 1; SELECT 2;  SELECT 3;");
    ASSERT_EQ(split.statements.size(), 3u);
    EXPECT_EQ(split.statements[1], "SELECT 2;");
    EXPECT_FALSE(split.pending);
}

TEST(StatementSplitter, UnfinishedStatementIsPending) {
    auto split = splitStatements("SELECT 1; SELECT *\n  FROM t");
    ASSERT_EQ(split.statements.size(), 1u);
    EXPECT_TRUE(split.pending);
    EXPECT_EQ(split.remainder, " SELECT *\n  FROM t");
}

TEST(StatementSplitter, StatementSpanningLinesIsOneStatement) {
    auto split = splitStatements("SELECT *\nFROM t\nWHERE id = 1;\n");
    ASSERT_EQ(split.statements.size(), 1u);
    EXPECT_EQ(split.statements[0], "SELECT *\nFROM t\nWHERE id = 1;");
}

TEST(StatementSplitter, SemicolonInStringDoesNotEndTheStatement) {
    auto split = splitStatements("INSERT INTO t VALUES ('a;b');");
    ASSERT_EQ(split.statements.size(), 1u);
    EXPECT_EQ(split.statements[0], "INSERT INTO t VALUES ('a;b');");
}

TEST(StatementSplitter, EscapedQuoteStaysInsideTheString) {
    auto split = splitStatements("INSERT INTO t VALUES ('it''s; ok');");
    ASSERT_EQ(split.statements.size(), 1u);
}

TEST(StatementSplitter, SemicolonInQuotedIdentifierDoesNotEndTheStatement) {
    auto split = splitStatements("SELECT \"a;b\" FROM t;");
    ASSERT_EQ(split.statements.size(), 1u);
}

TEST(StatementSplitter, SemicolonInLineCommentDoesNotEndTheStatement) {
    auto split = splitStatements("SELECT 1 -- not the end;\n;");
    ASSERT_EQ(split.statements.size(), 1u);
    EXPECT_EQ(split.statements[0], "SELECT 1 -- not the end;\n;");
}

TEST(StatementSplitter, SemicolonInBlockCommentDoesNotEndTheStatement) {
    auto split = splitStatements("SELECT /* ; */ 1;");
    ASSERT_EQ(split.statements.size(), 1u);
}

TEST(StatementSplitter, OpenStringKeepsReading) {
    auto split = splitStatements("SELECT 'abc;\n");
    EXPECT_TRUE(split.statements.empty());
    EXPECT_TRUE(split.pending);
}

TEST(StatementSplitter, EmptyStatementsAreDropped) {
    auto split = splitStatements(";; ;\n;");
    EXPECT_TRUE(split.statements.empty());
    EXPECT_FALSE(split.pending);
}

TEST(StatementSplitter, OnlyACommentIsNotPending) {
    auto split = splitStatements("-- nothing here\n");
    EXPECT_TRUE(split.statements.empty());
    EXPECT_FALSE(split.pending);

    split = splitStatements("/* nor here */");
    EXPECT_FALSE(split.pending);
}

TEST(StatementSplitter, EmptyInput) {
    auto split = splitStatements("");
    EXPECT_TRUE(split.statements.empty());
    EXPECT_FALSE(split.pending);
}
