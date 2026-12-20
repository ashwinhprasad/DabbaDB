// tests/parser/expression_test.cpp
#include <gtest/gtest.h>
#include "parser/ast.h"
#include "parser/parser.h"
#include "parser_test_util.h"

#include <cstdint>
#include <limits>
#include <string>

using namespace parser;
using parser_test::exprErrorOf;
using parser_test::exprSexp;

namespace {

const LiteralExpr::Value& literalOf(const ParseResult<ExprRef>& result) {
    static const LiteralExpr::Value none{};
    EXPECT_TRUE(result.isOk());
    if (!result.isOk()) {
        return none;
    }
    const auto* literal = exprAs<LiteralExpr>(*result.value());
    EXPECT_NE(literal, nullptr);
    return literal ? literal->value : none;
}

// ---- literals -------------------------------------------------------------

TEST(ParserExpressionTest, IntegerLiteralIsInt64) {
    auto result = parseExpression("42");
    const auto& value = literalOf(result);
    ASSERT_TRUE(std::holds_alternative<int64_t>(value));
    EXPECT_EQ(std::get<int64_t>(value), 42);
}

TEST(ParserExpressionTest, SmallIntegerStaysInt64) {
    auto result = parseExpression("1");
    EXPECT_TRUE(std::holds_alternative<int64_t>(literalOf(result)));
}

TEST(ParserExpressionTest, LeadingZerosAreDecimal) {
    EXPECT_EQ(exprSexp("007"), "7");
}

TEST(ParserExpressionTest, FloatLiteral) {
    auto result = parseExpression("2.5");
    const auto& value = literalOf(result);
    ASSERT_TRUE(std::holds_alternative<double>(value));
    EXPECT_DOUBLE_EQ(std::get<double>(value), 2.5);
}

TEST(ParserExpressionTest, ExponentAndLeadingDotFloats) {
    EXPECT_EQ(exprSexp("1e3"), "1000.0");
    EXPECT_EQ(exprSexp(".5"), "0.5");
    EXPECT_EQ(exprSexp("2.5E-1"), "0.25");
}

TEST(ParserExpressionTest, WholeNumberDoubleStillPrintsAsDouble) {
    EXPECT_EQ(exprSexp("3.0"), "3.0");
}

TEST(ParserExpressionTest, StringLiteral) {
    auto result = parseExpression("'it''s'");
    const auto& value = literalOf(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(value));
    EXPECT_EQ(std::get<std::string>(value), "it's");
}

TEST(ParserExpressionTest, BooleanLiterals) {
    auto t = parseExpression("TRUE");
    auto f = parseExpression("false");
    ASSERT_TRUE(std::holds_alternative<bool>(literalOf(t)));
    EXPECT_TRUE(std::get<bool>(literalOf(t)));
    EXPECT_FALSE(std::get<bool>(literalOf(f)));
}

// ---- negative literals ----------------------------------------------------

TEST(ParserExpressionTest, MinusIsFoldedIntoNumericLiterals) {
    auto result = parseExpression("-5");
    const auto& value = literalOf(result);
    ASSERT_TRUE(std::holds_alternative<int64_t>(value));
    EXPECT_EQ(std::get<int64_t>(value), -5);

    EXPECT_EQ(exprSexp("-2.5"), "-2.5");
}

TEST(ParserExpressionTest, Int64MinAndMaxRoundTrip) {
    auto min = parseExpression("-9223372036854775808");
    auto max = parseExpression("9223372036854775807");
    EXPECT_EQ(std::get<int64_t>(literalOf(min)), std::numeric_limits<int64_t>::min());
    EXPECT_EQ(std::get<int64_t>(literalOf(max)), std::numeric_limits<int64_t>::max());
}

TEST(ParserExpressionTest, Int64OverflowIsAnError) {
    EXPECT_EQ(exprErrorOf("9223372036854775808"),
              "1:1: integer literal 9223372036854775808 is out of range for a 64-bit integer");
    EXPECT_EQ(exprErrorOf("-9223372036854775809"),
              "1:1: integer literal -9223372036854775809 is out of range for a 64-bit integer");
    EXPECT_NE(exprErrorOf("99999999999999999999999999"), "OK");
}

TEST(ParserExpressionTest, FloatOverflowIsAnError) {
    EXPECT_NE(exprErrorOf("1e999"), "OK");
}

TEST(ParserExpressionTest, MinusOnNonLiteralIsNegate) {
    EXPECT_EQ(exprSexp("-x"), "(neg x)");
    EXPECT_EQ(exprSexp("-(1 + 2)"), "(neg (+ 1 2))");
    EXPECT_EQ(exprSexp("- -x"), "(neg (neg x))");
}

TEST(ParserExpressionTest, DoubleDashStartsAComment) {
    EXPECT_EQ(exprSexp("a --x\n + 1"), "(+ a 1)");
    EXPECT_EQ(exprErrorOf("--x"), "1:4: expected an expression but found end of input");
}

TEST(ParserExpressionTest, DoubleMinusOnLiteral) {
    EXPECT_EQ(exprSexp("- -5"), "(neg -5)");
}

TEST(ParserExpressionTest, BinaryMinusIsNotFolded) {
    EXPECT_EQ(exprSexp("a - 5"), "(- a 5)");
    EXPECT_EQ(exprSexp("a - -5"), "(- a -5)");
    EXPECT_EQ(exprSexp("1-2"), "(- 1 2)");
}

// ---- column references ----------------------------------------------------

TEST(ParserExpressionTest, ColumnReference) {
    auto result = parseExpression("balance");
    ASSERT_TRUE(result.isOk());
    const auto* ref = exprAs<ColumnRefExpr>(*result.value());
    ASSERT_NE(ref, nullptr);
    EXPECT_FALSE(ref->table.has_value());
    EXPECT_EQ(ref->column, "balance");
}

TEST(ParserExpressionTest, QualifiedColumnReference) {
    auto result = parseExpression("users.balance");
    ASSERT_TRUE(result.isOk());
    const auto* ref = exprAs<ColumnRefExpr>(*result.value());
    ASSERT_NE(ref, nullptr);
    ASSERT_TRUE(ref->table.has_value());
    EXPECT_EQ(*ref->table, "users");
    EXPECT_EQ(ref->column, "balance");
}

TEST(ParserExpressionTest, NamesKeepTheirCase) {
    EXPECT_EQ(exprSexp("Users.BalanceX"), "Users.BalanceX");
}

TEST(ParserExpressionTest, QuotedColumnMayBeAKeyword) {
    EXPECT_EQ(exprSexp("\"select\""), "select");
    EXPECT_EQ(exprSexp("t.\"order\""), "t.order");
}

TEST(ParserExpressionTest, NodePositionsPointIntoTheSource) {
    auto result = parseExpression("  a +\n  b");
    ASSERT_TRUE(result.isOk());
    const auto* binary = exprAs<BinaryExpr>(*result.value());
    ASSERT_NE(binary, nullptr);
    EXPECT_EQ(binary->pos, (SourcePos{1, 5}));        // the '+'
    EXPECT_EQ(binary->left->pos, (SourcePos{1, 3}));  // a
    EXPECT_EQ(binary->right->pos, (SourcePos{2, 3})); // b
}

// ---- precedence & associativity -------------------------------------------

TEST(ParserExpressionTest, MultiplicationBindsTighterThanAddition) {
    EXPECT_EQ(exprSexp("a + b * c"), "(+ a (* b c))");
    EXPECT_EQ(exprSexp("a * b + c"), "(+ (* a b) c)");
    EXPECT_EQ(exprSexp("a - b / c"), "(- a (/ b c))");
}

TEST(ParserExpressionTest, ArithmeticIsLeftAssociative) {
    EXPECT_EQ(exprSexp("a - b - c"), "(- (- a b) c)");
    EXPECT_EQ(exprSexp("a / b / c"), "(/ (/ a b) c)");
    EXPECT_EQ(exprSexp("a - b + c"), "(+ (- a b) c)");
    EXPECT_EQ(exprSexp("a / b * c"), "(* (/ a b) c)");
}

TEST(ParserExpressionTest, UnaryMinusBindsTighterThanMultiplication) {
    EXPECT_EQ(exprSexp("-a * b"), "(* (neg a) b)");
    EXPECT_EQ(exprSexp("a * -b"), "(* a (neg b))");
    EXPECT_EQ(exprSexp("-2 * 3"), "(* -2 3)");
}

TEST(ParserExpressionTest, ParenthesesOverridePrecedence) {
    EXPECT_EQ(exprSexp("(a + b) * c"), "(* (+ a b) c)");
    EXPECT_EQ(exprSexp("a - (b - c)"), "(- a (- b c))");
    EXPECT_EQ(exprSexp("((a))"), "a");
}

TEST(ParserExpressionTest, ArithmeticBindsTighterThanComparison) {
    EXPECT_EQ(exprSexp("a + 1 > b * 2"), "(> (+ a 1) (* b 2))");
}

TEST(ParserExpressionTest, AllComparisonOperators) {
    EXPECT_EQ(exprSexp("a = 1"), "(= a 1)");
    EXPECT_EQ(exprSexp("a <> 1"), "(<> a 1)");
    EXPECT_EQ(exprSexp("a != 1"), "(<> a 1)");
    EXPECT_EQ(exprSexp("a < 1"), "(< a 1)");
    EXPECT_EQ(exprSexp("a <= 1"), "(<= a 1)");
    EXPECT_EQ(exprSexp("a > 1"), "(> a 1)");
    EXPECT_EQ(exprSexp("a >= 1"), "(>= a 1)");
}

TEST(ParserExpressionTest, ComparisonBindsTighterThanAnd) {
    EXPECT_EQ(exprSexp("a = 1 AND b = 2"), "(and (= a 1) (= b 2))");
}

TEST(ParserExpressionTest, AndBindsTighterThanOr) {
    EXPECT_EQ(exprSexp("a OR b AND c"), "(or a (and b c))");
    EXPECT_EQ(exprSexp("a AND b OR c"), "(or (and a b) c)");
    EXPECT_EQ(exprSexp("a = 1 OR b = 2 AND c = 3"),
              "(or (= a 1) (and (= b 2) (= c 3)))");
}

TEST(ParserExpressionTest, AndOrAreLeftAssociative) {
    EXPECT_EQ(exprSexp("a AND b AND c"), "(and (and a b) c)");
    EXPECT_EQ(exprSexp("a OR b OR c"), "(or (or a b) c)");
}

TEST(ParserExpressionTest, NotBindsLooserThanComparison) {
    EXPECT_EQ(exprSexp("NOT a = b"), "(not (= a b))");
}

TEST(ParserExpressionTest, NotBindsTighterThanAnd) {
    EXPECT_EQ(exprSexp("NOT a AND b"), "(and (not a) b)");
    EXPECT_EQ(exprSexp("a AND NOT b"), "(and a (not b))");
    EXPECT_EQ(exprSexp("NOT a OR NOT b"), "(or (not a) (not b))");
}

TEST(ParserExpressionTest, NotNests) {
    EXPECT_EQ(exprSexp("NOT NOT a"), "(not (not a))");
    EXPECT_EQ(exprSexp("NOT (a AND b)"), "(not (and a b))");
}

TEST(ParserExpressionTest, KeywordsInExpressionsAreCaseInsensitive) {
    EXPECT_EQ(exprSexp("a and b Or not c"), "(or (and a b) (not c))");
}

TEST(ParserExpressionTest, ComparingBooleanLiteral) {
    EXPECT_EQ(exprSexp("active = TRUE"), "(= active true)");
}

TEST(ParserExpressionTest, ComplexPredicate) {
    EXPECT_EQ(exprSexp("(balance * 1.1 > 100 OR name = 'bob') AND NOT active"),
              "(and (or (> (* balance 1.1) 100) (= name 'bob')) (not active))");
}

TEST(ParserExpressionTest, ComparisonOfParenthesisedComparisonsIsAllowed) {
    EXPECT_EQ(exprSexp("(a < b) = (c < d)"), "(= (< a b) (< c d))");
}

// ---- errors ---------------------------------------------------------------

TEST(ParserExpressionTest, ChainedComparisonIsRejected) {
    EXPECT_EQ(exprErrorOf("a < b < c"),
              "1:7: comparison operators cannot be chained; use parentheses or AND");
    EXPECT_EQ(exprErrorOf("a = b = c"),
              "1:7: comparison operators cannot be chained; use parentheses or AND");
}

TEST(ParserExpressionTest, MissingOperand) {
    EXPECT_EQ(exprErrorOf("a +"), "1:4: expected an expression but found end of input");
    EXPECT_EQ(exprErrorOf("* 2"), "1:1: expected an expression but found '*'");
    EXPECT_EQ(exprErrorOf("a = "), "1:5: expected an expression but found end of input");
}

TEST(ParserExpressionTest, EmptyExpression) {
    EXPECT_EQ(exprErrorOf(""), "1:1: expected an expression but found end of input");
}

TEST(ParserExpressionTest, UnbalancedParentheses) {
    EXPECT_EQ(exprErrorOf("(a + b"), "1:7: expected ')' but found end of input");
    EXPECT_EQ(exprErrorOf("a + b)"), "1:6: expected end of expression but found ')'");
    EXPECT_EQ(exprErrorOf("()"), "1:2: expected an expression but found ')'");
}

TEST(ParserExpressionTest, TrailingTokens) {
    EXPECT_EQ(exprErrorOf("a b"), "1:3: expected end of expression but found 'b'");
    EXPECT_EQ(exprErrorOf("1 2"), "1:3: expected end of expression but found number '2'");
}

TEST(ParserExpressionTest, NullIsNotSupported) {
    EXPECT_EQ(exprErrorOf("NULL"), "1:1: NULL is not supported");
    EXPECT_EQ(exprErrorOf("a = NULL"), "1:5: NULL is not supported");
    EXPECT_EQ(exprErrorOf("a IS NULL"), "1:3: IS is not supported");
}

TEST(ParserExpressionTest, UnsupportedPredicateKeywords) {
    EXPECT_EQ(exprErrorOf("a IN (1, 2)"), "1:3: IN is not supported");
    EXPECT_EQ(exprErrorOf("a LIKE 'x%'"), "1:3: LIKE is not supported");
    EXPECT_EQ(exprErrorOf("a BETWEEN 1 AND 2"), "1:3: BETWEEN is not supported");
}

TEST(ParserExpressionTest, FunctionCalls) {
    EXPECT_EQ(exprSexp("COUNT(x)"), "(call COUNT x)");
    EXPECT_EQ(exprSexp("COUNT(*)"), "(call COUNT *)");
    EXPECT_EQ(exprSexp("1 + abs(x * 2)"), "(+ 1 (call abs (* x 2)))");
    EXPECT_EQ(exprSexp("SUM(a) / COUNT(*)"), "(/ (call SUM a) (call COUNT *))");
    EXPECT_EQ(exprSexp("MAX(t.c)"), "(call MAX t.c)");
    EXPECT_EQ(exprErrorOf("f(1, 2)"), "1:4: expected ')' but found ','");
    EXPECT_EQ(exprErrorOf("f(*"), "1:4: expected ')' but found end of input");
}

TEST(ParserExpressionTest, ReservedWordCannotBeAColumn) {
    EXPECT_EQ(exprErrorOf("t.from"),
              "1:3: expected column name but found 'FROM' (a reserved word; quote it to use it as a name)");
    EXPECT_EQ(exprErrorOf("select + 1"), "1:1: expected an expression but found 'SELECT'");
}

TEST(ParserExpressionTest, DanglingDot) {
    EXPECT_EQ(exprErrorOf("t."), "1:3: expected column name but found end of input");
}

TEST(ParserExpressionTest, LexErrorsSurface) {
    EXPECT_EQ(exprErrorOf("a @ b"), "1:3: unexpected character '@'");
}

TEST(ParserExpressionTest, StarIsNotAnExpression) {
    EXPECT_EQ(exprErrorOf("*"), "1:1: expected an expression but found '*'");
    EXPECT_EQ(exprErrorOf("a + *"), "1:5: expected an expression but found '*'");
}

// ---- depth limits ---------------------------------------------------------

TEST(ParserExpressionTest, DeepParenthesesAreRejectedNotCrashed) {
    std::string sql = std::string(100000, '(') + "1" + std::string(100000, ')');
    std::string err = exprErrorOf(sql);
    EXPECT_NE(err.find("nested too deeply"), std::string::npos) << err;
}

TEST(ParserExpressionTest, ParenthesesJustUnderTheLimitParse) {
    const std::size_t depth = MAX_NESTING_DEPTH - 2;
    std::string sql = std::string(depth, '(') + "1" + std::string(depth, ')');
    EXPECT_EQ(exprSexp(sql), "1");
}

TEST(ParserExpressionTest, DeepNotChainIsRejectedNotCrashed) {
    std::string sql;
    for (int i = 0; i < 100000; ++i) {
        sql += "NOT ";
    }
    sql += "a";
    EXPECT_NE(exprErrorOf(sql).find("nested too deeply"), std::string::npos);
}

TEST(ParserExpressionTest, DeepUnaryMinusChainIsRejectedNotCrashed) {
    std::string sql;
    for (int i = 0; i < 100000; ++i) {
        sql += "- "; // "--" would start a comment
    }
    sql += "a";
    EXPECT_NE(exprErrorOf(sql).find("nested too deeply"), std::string::npos);
}

TEST(ParserExpressionTest, LongOperatorChainIsRejectedNotCrashed) {
    std::string sql = "1";
    for (int i = 0; i < 100000; ++i) {
        sql += "+1";
    }
    EXPECT_NE(exprErrorOf(sql).find("too complex"), std::string::npos);
}

TEST(ParserExpressionTest, ModerateOperatorChainParses) {
    std::string sql = "1";
    for (int i = 0; i < 500; ++i) {
        sql += "+1";
    }
    auto result = parseExpression(sql);
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(result.value()->depth, 501u);
}

} // namespace
