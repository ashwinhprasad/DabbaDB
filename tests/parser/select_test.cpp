// tests/parser/select_test.cpp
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

TEST(ParserSelectTest, SelectStar) {
    EXPECT_EQ(sexp("SELECT * FROM users"), "(select (items *) (from users))");
}

TEST(ParserSelectTest, ColumnList) {
    EXPECT_EQ(sexp("SELECT id, name, balance FROM users"),
              "(select (items id name balance) (from users))");
}

TEST(ParserSelectTest, KeywordsAreCaseInsensitive) {
    EXPECT_EQ(sexp("select a from t where a = 1"),
              "(select (items a) (from t) (where (= a 1)))");
    EXPECT_EQ(sexp("SeLeCt A FrOm T"), "(select (items A) (from T))");
}

TEST(ParserSelectTest, TrailingSemicolonIsOptional) {
    EXPECT_EQ(sexp("SELECT a FROM t;"), sexp("SELECT a FROM t"));
    EXPECT_EQ(sexp("SELECT a FROM t ;  "), sexp("SELECT a FROM t"));
}

TEST(ParserSelectTest, WhitespaceAndCommentsAreIgnored) {
    EXPECT_EQ(sexp("SELECT\n  a, -- the a column\n  b /* and b */\nFROM\tt\n"),
              "(select (items a b) (from t))");
}

TEST(ParserSelectTest, Distinct) {
    EXPECT_EQ(sexp("SELECT DISTINCT a FROM t"), "(select distinct (items a) (from t))");

    auto result = parse("SELECT DISTINCT a FROM t");
    const auto* select = as<SelectStatement>(result);
    ASSERT_NE(select, nullptr);
    EXPECT_TRUE(select->distinct);

    auto plain = parse("SELECT a FROM t");
    EXPECT_FALSE(as<SelectStatement>(plain)->distinct);
}

TEST(ParserSelectTest, ExpressionsInTheSelectList) {
    EXPECT_EQ(sexp("SELECT balance * 1.5, -id, 'x', TRUE FROM t"),
              "(select (items (* balance 1.5) (neg id) 'x' true) (from t))");
}

TEST(ParserSelectTest, SelectWithoutColumnReferences) {
    EXPECT_EQ(sexp("SELECT 1 FROM t"), "(select (items 1) (from t))");
}

TEST(ParserSelectTest, ColumnAliasWithAs) {
    EXPECT_EQ(sexp("SELECT a AS x, b + 1 AS y FROM t"),
              "(select (items (as a x) (as (+ b 1) y)) (from t))");
}

TEST(ParserSelectTest, ColumnAliasWithoutAs) {
    EXPECT_EQ(sexp("SELECT a x, b y FROM t"), "(select (items (as a x) (as b y)) (from t))");
}

TEST(ParserSelectTest, QuotedAliasMayBeAKeyword) {
    EXPECT_EQ(sexp("SELECT a AS \"from\" FROM t"), "(select (items (as a from)) (from t))");
}

TEST(ParserSelectTest, QualifiedStar) {
    EXPECT_EQ(sexp("SELECT t.* FROM t"), "(select (items t.*) (from t))");
    EXPECT_EQ(sexp("SELECT t.*, u.a FROM t, u"),
              "(select (items t.* u.a) (from t) (cross-join u))");
}

TEST(ParserSelectTest, StarMayBeMixedWithColumns) {
    EXPECT_EQ(sexp("SELECT *, a FROM t"), "(select (items * a) (from t))");
    EXPECT_EQ(sexp("SELECT a, * FROM t"), "(select (items a *) (from t))");
}

TEST(ParserSelectTest, QualifiedColumns) {
    EXPECT_EQ(sexp("SELECT users.id FROM users"), "(select (items users.id) (from users))");
}

TEST(ParserSelectTest, StarItemShape) {
    auto result = parse("SELECT *, t.* FROM t");
    const auto* select = as<SelectStatement>(result);
    ASSERT_NE(select, nullptr);
    ASSERT_EQ(select->items.size(), 2u);
    const auto* bare      = exprAs<StarExpr>(*select->items[0].expr);
    const auto* qualified = exprAs<StarExpr>(*select->items[1].expr);
    ASSERT_NE(bare, nullptr);
    ASSERT_NE(qualified, nullptr);
    EXPECT_FALSE(bare->table.has_value());
    EXPECT_EQ(qualified->table, "t");
    EXPECT_FALSE(select->items[0].alias.has_value());
}

TEST(ParserSelectTest, TableAlias) {
    EXPECT_EQ(sexp("SELECT u.a FROM users u"), "(select (items u.a) (from (as users u)))");
    EXPECT_EQ(sexp("SELECT u.a FROM users AS u"), "(select (items u.a) (from (as users u)))");
}

TEST(ParserSelectTest, TableReferenceFields) {
    auto result = parse("SELECT a FROM  users u");
    const auto* select = as<SelectStatement>(result);
    ASSERT_NE(select, nullptr);
    EXPECT_EQ(select->from.name, "users");
    EXPECT_EQ(select->from.alias, "u");
    EXPECT_EQ(select->from.pos, (SourcePos{1, 16}));
    EXPECT_TRUE(select->joins.empty());
    EXPECT_EQ(select->where, nullptr);
}

TEST(ParserSelectTest, Where) {
    EXPECT_EQ(sexp("SELECT a FROM t WHERE a > 1 AND b <> 'x'"),
              "(select (items a) (from t) (where (and (> a 1) (<> b 'x'))))");
}

TEST(ParserSelectTest, WhereWithAliasedTable) {
    EXPECT_EQ(sexp("SELECT a FROM t x WHERE x.a = 1"),
              "(select (items a) (from (as t x)) (where (= x.a 1)))");
}

TEST(ParserSelectTest, WhereIsPresentOnTheAst) {
    auto result = parse("SELECT a FROM t WHERE a = 1");
    const auto* select = as<SelectStatement>(result);
    ASSERT_NE(select, nullptr);
    ASSERT_NE(select->where, nullptr);
    EXPECT_EQ(toString(*select->where), "(= a 1)");
}

TEST(ParserSelectTest, MultiLineQuery) {
    EXPECT_EQ(sexp("SELECT a\nFROM t\nWHERE a = 1\n"),
              "(select (items a) (from t) (where (= a 1)))");
}

// ---- joins ----------------------------------------------------------------

TEST(ParserSelectTest, InnerJoin) {
    EXPECT_EQ(sexp("SELECT * FROM a JOIN b ON a.id = b.id"),
              "(select (items *) (from a) (inner-join b (= a.id b.id)))");
    EXPECT_EQ(sexp("SELECT * FROM a INNER JOIN b ON a.id = b.id"),
              "(select (items *) (from a) (inner-join b (= a.id b.id)))");
}

TEST(ParserSelectTest, CrossJoin) {
    EXPECT_EQ(sexp("SELECT * FROM a CROSS JOIN b"),
              "(select (items *) (from a) (cross-join b))");
}

TEST(ParserSelectTest, CommaJoinIsACrossJoin) {
    EXPECT_EQ(sexp("SELECT * FROM a, b"), "(select (items *) (from a) (cross-join b))");
    EXPECT_EQ(sexp("SELECT * FROM a, b, c WHERE a.x = b.x"),
              "(select (items *) (from a) (cross-join b) (cross-join c) (where (= a.x b.x)))");
}

TEST(ParserSelectTest, JoinAliases) {
    EXPECT_EQ(sexp("SELECT * FROM a x JOIN b AS y ON x.id = y.id"),
              "(select (items *) (from (as a x)) (inner-join (as b y) (= x.id y.id)))");
    EXPECT_EQ(sexp("SELECT * FROM a x, b y"),
              "(select (items *) (from (as a x)) (cross-join (as b y)))");
}

TEST(ParserSelectTest, MultipleJoinsKeepSourceOrder) {
    EXPECT_EQ(sexp("SELECT * FROM a JOIN b ON a.i = b.i CROSS JOIN c JOIN d ON c.i = d.i, e"),
              "(select (items *) (from a) (inner-join b (= a.i b.i)) (cross-join c) "
              "(inner-join d (= c.i d.i)) (cross-join e))");
}

TEST(ParserSelectTest, JoinConditionMayBeCompound) {
    EXPECT_EQ(sexp("SELECT * FROM a JOIN b ON a.x = b.x AND a.y < b.y WHERE a.z > 0"),
              "(select (items *) (from a) (inner-join b (and (= a.x b.x) (< a.y b.y))) "
              "(where (> a.z 0)))");
}

TEST(ParserSelectTest, JoinClauseFields) {
    auto result = parse("SELECT * FROM a JOIN b ON a.i = b.i CROSS JOIN c");
    const auto* select = as<SelectStatement>(result);
    ASSERT_NE(select, nullptr);
    ASSERT_EQ(select->joins.size(), 2u);
    EXPECT_EQ(select->joins[0].type, JoinType::Inner);
    EXPECT_EQ(select->joins[0].table.name, "b");
    ASSERT_NE(select->joins[0].condition, nullptr);
    EXPECT_EQ(select->joins[1].type, JoinType::Cross);
    EXPECT_EQ(select->joins[1].table.name, "c");
    EXPECT_EQ(select->joins[1].condition, nullptr);
}

TEST(ParserSelectTest, SelfJoinWithAliases) {
    EXPECT_EQ(sexp("SELECT x.a, y.a FROM t x JOIN t y ON x.id = y.id"),
              "(select (items x.a y.a) (from (as t x)) (inner-join (as t y) (= x.id y.id)))");
}

// ---- errors ---------------------------------------------------------------

TEST(ParserSelectTest, MissingSelectList) {
    EXPECT_EQ(errorOf("SELECT FROM t"), "1:8: expected an expression but found 'FROM'");
    EXPECT_EQ(errorOf("SELECT"), "1:7: expected an expression but found end of input");
}

TEST(ParserSelectTest, TrailingCommaInSelectList) {
    EXPECT_EQ(errorOf("SELECT a, FROM t"), "1:11: expected an expression but found 'FROM'");
}

TEST(ParserSelectTest, MissingFrom) {
    EXPECT_EQ(errorOf("SELECT a"), "1:9: expected 'FROM' but found end of input");
    EXPECT_EQ(errorOf("SELECT a WHERE a = 1"), "1:10: expected 'FROM' but found 'WHERE'");
}

TEST(ParserSelectTest, MissingTable) {
    EXPECT_EQ(errorOf("SELECT a FROM"), "1:14: expected table name but found end of input");
    EXPECT_EQ(errorOf("SELECT a FROM WHERE a = 1"),
              "1:15: expected table name but found 'WHERE' (a reserved word; quote it to use it as a name)");
}

TEST(ParserSelectTest, ReservedWordAsTableName) {
    EXPECT_EQ(errorOf("SELECT a FROM select"),
              "1:15: expected table name but found 'SELECT' (a reserved word; quote it to use it as a name)");
    EXPECT_EQ(sexp("SELECT a FROM \"select\""), "(select (items a) (from select))");
}

TEST(ParserSelectTest, MissingAliasAfterAs) {
    EXPECT_EQ(errorOf("SELECT a AS FROM t"),
              "1:13: expected alias but found 'FROM' (a reserved word; quote it to use it as a name)");
    EXPECT_EQ(errorOf("SELECT a FROM t AS"), "1:19: expected alias but found end of input");
}

TEST(ParserSelectTest, EmptyWhere) {
    EXPECT_EQ(errorOf("SELECT a FROM t WHERE"),
              "1:22: expected an expression but found end of input");
}

TEST(ParserSelectTest, JoinWithoutOn) {
    EXPECT_EQ(errorOf("SELECT * FROM a JOIN b"), "1:23: expected 'ON' but found end of input");
    EXPECT_EQ(errorOf("SELECT * FROM a JOIN b WHERE a.i = 1"), "1:24: expected 'ON' but found 'WHERE'");
}

TEST(ParserSelectTest, OnWithoutExpression) {
    EXPECT_EQ(errorOf("SELECT * FROM a JOIN b ON"),
              "1:26: expected an expression but found end of input");
}

TEST(ParserSelectTest, CrossJoinTakesNoOn) {
    EXPECT_EQ(errorOf("SELECT * FROM a CROSS JOIN b ON a.i = b.i"),
              "1:30: expected end of statement but found 'ON'");
}

TEST(ParserSelectTest, InnerWithoutJoin) {
    EXPECT_EQ(errorOf("SELECT * FROM a INNER b"), "1:23: expected 'JOIN' but found 'b'");
    EXPECT_EQ(errorOf("SELECT * FROM a CROSS b"), "1:23: expected 'JOIN' but found 'b'");
}

TEST(ParserSelectTest, TooManyTrailingNames) {
    EXPECT_EQ(errorOf("SELECT a FROM t u v"), "1:19: expected end of statement but found 'v'");
}

TEST(ParserSelectTest, UnsupportedClausesAreNamed) {
    EXPECT_EQ(errorOf("SELECT a FROM t ORDER BY a"), "1:17: ORDER is not supported");
    EXPECT_EQ(errorOf("SELECT a FROM t LIMIT 5"), "1:17: LIMIT is not supported");
    EXPECT_EQ(errorOf("SELECT a FROM t OFFSET 5"), "1:17: OFFSET is not supported");
    EXPECT_EQ(errorOf("SELECT a FROM t GROUP BY a ORDER BY a"), "1:28: ORDER is not supported");
    EXPECT_EQ(errorOf("SELECT a FROM t UNION SELECT a FROM u"), "1:17: UNION is not supported");
}

TEST(ParserSelectTest, OuterJoinsAreNotSupported) {
    EXPECT_EQ(errorOf("SELECT * FROM a LEFT JOIN b ON a.i = b.i"), "1:17: LEFT is not supported");
    EXPECT_EQ(errorOf("SELECT * FROM a RIGHT JOIN b ON a.i = b.i"), "1:17: RIGHT is not supported");
    EXPECT_EQ(errorOf("SELECT * FROM a FULL JOIN b ON a.i = b.i"), "1:17: FULL is not supported");
}

TEST(ParserSelectTest, GroupByAndHaving) {
    EXPECT_EQ(sexp("SELECT g, COUNT(*) FROM t GROUP BY g"),
              "(select (items g (call COUNT *)) (from t) (group-by g))");
    EXPECT_EQ(sexp("SELECT a, b, SUM(c) AS s FROM t WHERE c > 0 GROUP BY a, b + 1 HAVING SUM(c) > 10"),
              "(select (items a b (as (call SUM c) s)) (from t) (where (> c 0)) (group-by a (+ b 1))"
              " (having (> (call SUM c) 10)))");
    EXPECT_EQ(sexp("SELECT COUNT(x) FROM t"), "(select (items (call COUNT x)) (from t))");
}

TEST(ParserSelectTest, GroupByErrors) {
    EXPECT_EQ(errorOf("SELECT a FROM t GROUP a"), "1:23: expected 'BY' but found 'a'");
    EXPECT_EQ(errorOf("SELECT a FROM t GROUP BY"), "1:25: expected an expression but found end of input");
    EXPECT_EQ(errorOf("SELECT a FROM t GROUP BY a,"), "1:28: expected an expression but found end of input");
    EXPECT_EQ(errorOf("SELECT a FROM t HAVING"), "1:23: expected an expression but found end of input");
    EXPECT_EQ(errorOf("SELECT COUNT(* FROM t"), "1:16: expected ')' but found 'FROM'");
    EXPECT_EQ(errorOf("SELECT COUNT() FROM t"), "1:14: expected an expression but found ')'");
}

TEST(ParserSelectTest, NullIsNotSupported) {
    EXPECT_EQ(errorOf("SELECT a FROM t WHERE a IS NULL"), "1:25: IS is not supported");
    EXPECT_EQ(errorOf("SELECT NULL FROM t"), "1:8: NULL is not supported");
}

TEST(ParserSelectTest, SubqueriesAreNotSupported) {
    EXPECT_EQ(errorOf("SELECT a FROM (SELECT a FROM t)"),
              "1:15: expected table name but found '('");
    EXPECT_EQ(errorOf("SELECT a FROM t WHERE a = (SELECT 1 FROM t)"),
              "1:28: expected an expression but found 'SELECT'");
}

} // namespace
