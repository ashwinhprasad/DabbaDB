// tests/planner/select_test.cpp
#include <gtest/gtest.h>

#include "planner_test_util.h"

using namespace planner_test;
using access_method::ColumnType;

// ─── Plan shape ──────────────────────────────────────────────────────────────

TEST(PlannerSelectTest, SingleColumn) {
    EXPECT_EQ(plan("SELECT id FROM users"), "(project (users.id) (scan users))");
}

TEST(PlannerSelectTest, WhereBecomesAFilterUnderTheProject) {
    EXPECT_EQ(plan("SELECT name FROM users WHERE id > 1"),
              "(project (users.name) (filter (> users.id 1) (scan users)))");
}

TEST(PlannerSelectTest, StarStillGetsAProject) {
    EXPECT_EQ(plan("SELECT * FROM orders"),
              "(project (orders.oid orders.user_id orders.total) (scan orders))");
}

TEST(PlannerSelectTest, TrailingSemicolon) {
    EXPECT_EQ(plan("SELECT id FROM users;"), "(project (users.id) (scan users))");
}

TEST(PlannerSelectTest, ComputedItemsAreNamed) {
    EXPECT_EQ(plan("SELECT id, balance * 2 FROM users"),
              "(project (users.id (as (* users.balance 2) expr2)) (scan users))");
}

TEST(PlannerSelectTest, AliasRenamesAnItem) {
    EXPECT_EQ(plan("SELECT id AS ident, balance AS b FROM users"),
              "(project ((as users.id ident) (as users.balance b)) (scan users))");
}

TEST(PlannerSelectTest, AliasEqualToTheColumnNameIsBare) {
    EXPECT_EQ(plan("SELECT id AS id FROM users"), "(project (users.id) (scan users))");
}

TEST(PlannerSelectTest, GeneratedNameUsesTheItemPosition) {
    EXPECT_EQ(plan("SELECT id, id + 1, id + 2 FROM users"),
              "(project (users.id (as (+ users.id 1) expr2) (as (+ users.id 2) expr3)) "
              "(scan users))");
}

TEST(PlannerSelectTest, ConstantSelectItem) {
    EXPECT_EQ(plan("SELECT 1 AS one FROM users"), "(project ((as 1 one)) (scan users))");
}

TEST(PlannerSelectTest, DuplicateOutputNamesAreAllowedInTheLogicalPlan) {
    // Schema needs unique names; that is the physical planner's concern, not a SQL error.
    EXPECT_EQ(plan("SELECT id, id FROM users"), "(project (users.id users.id) (scan users))");
}

// ─── DISTINCT ────────────────────────────────────────────────────────────────

TEST(PlannerSelectTest, DistinctWrapsTheProject) {
    EXPECT_EQ(plan("SELECT DISTINCT name FROM users"),
              "(distinct (project (users.name) (scan users)))");
}

TEST(PlannerSelectTest, DistinctOverFilterAndProject) {
    EXPECT_EQ(plan("SELECT DISTINCT active FROM users WHERE id > 1"),
              "(distinct (project (users.active) (filter (> users.id 1) (scan users))))");
}

// ─── Output columns ──────────────────────────────────────────────────────────

TEST(PlannerSelectTest, OutputColumnsCarryNameTypeAndLength) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT id, name, balance * 2 AS b, active FROM users", catalog);
    ASSERT_NE(p, nullptr);
    const auto& out = p->output();
    ASSERT_EQ(out.size(), 4u);
    EXPECT_EQ(out[0].name, "id");
    EXPECT_EQ(out[0].type, ColumnType::INT32);
    EXPECT_EQ(out[1].name, "name");
    EXPECT_EQ(out[1].type, ColumnType::VARCHAR);
    EXPECT_EQ(out[1].length, 32u);
    EXPECT_EQ(out[2].name, "b");
    EXPECT_EQ(out[2].type, ColumnType::DOUBLE);
    EXPECT_FALSE(out[2].source.has_value());
    EXPECT_EQ(out[3].type, ColumnType::BOOLEAN);
}

TEST(PlannerSelectTest, PlainColumnsRememberTheirSource) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT total, oid FROM orders", catalog);
    ASSERT_NE(p, nullptr);
    ASSERT_TRUE(p->output()[0].source.has_value());
    EXPECT_EQ(p->output()[0].source->ordinal, 2u);
    EXPECT_EQ(p->output()[1].source->ordinal, 0u);
}

TEST(PlannerSelectTest, FilterAndDistinctKeepTheirChildsOutput) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT DISTINCT id FROM users WHERE id > 1", catalog);
    ASSERT_NE(p, nullptr);
    ASSERT_EQ(p->kind, planner::LogicalPlanKind::Distinct);
    ASSERT_EQ(p->output().size(), 1u);
    EXPECT_EQ(p->output()[0].name, "id");
}

TEST(PlannerSelectTest, TreeStructure) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT id FROM users WHERE id > 1", catalog);
    ASSERT_NE(p, nullptr);
    ASSERT_EQ(p->kind, planner::LogicalPlanKind::Project);
    ASSERT_EQ(p->childCount(), 1u);
    const auto* filter = p->childAt(0);
    ASSERT_EQ(filter->kind, planner::LogicalPlanKind::Filter);
    EXPECT_EQ(filter->output().size(), 4u);
    const auto* scan = planner::planAs<planner::LogicalScan>(*filter->childAt(0));
    ASSERT_NE(scan, nullptr);
    EXPECT_EQ(scan->table.table_name, "users");
    EXPECT_EQ(scan->table.file_name, "table_users");
    EXPECT_EQ(scan->relation, 0u);
    EXPECT_EQ(scan->childCount(), 0u);
}

TEST(PlannerSelectTest, ScanCarriesTheCatalogEntry) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT id FROM users", catalog);
    ASSERT_NE(p, nullptr);
    const auto* scan = planner::planAs<planner::LogicalScan>(*p->childAt(0));
    ASSERT_NE(scan, nullptr);
    ASSERT_EQ(scan->table.columns.size(), 4u);
    EXPECT_EQ(scan->table.columns[1].name, "name");
    EXPECT_EQ(scan->table.columns[1].length, 32u);
}

// ─── Aliases ─────────────────────────────────────────────────────────────────

TEST(PlannerSelectTest, TableAlias) {
    EXPECT_EQ(plan("SELECT u.id FROM users u"), "(project (u.id) (scan users u))");
    EXPECT_EQ(plan("SELECT u.id FROM users AS u"), "(project (u.id) (scan users u))");
}

TEST(PlannerSelectTest, AliasHidesTheTableName) {
    EXPECT_EQ(errorAt("SELECT users.id FROM users u"), "TableNotFound 1:8");
}

TEST(PlannerSelectTest, UnqualifiedColumnWorksWithAnAlias) {
    EXPECT_EQ(plan("SELECT id FROM users u"), "(project (u.id) (scan users u))");
}

// ─── Star expansion ──────────────────────────────────────────────────────────

TEST(PlannerSelectTest, QualifiedStar) {
    EXPECT_EQ(plan("SELECT users.* FROM users"),
              "(project (users.id users.name users.balance users.active) (scan users))");
    EXPECT_EQ(plan("SELECT u.* FROM users u"),
              "(project (u.id u.name u.balance u.active) (scan users u))");
}

TEST(PlannerSelectTest, StarMixedWithOtherItems) {
    EXPECT_EQ(plan("SELECT *, oid + 1 AS next FROM orders"),
              "(project (orders.oid orders.user_id orders.total (as (+ orders.oid 1) next)) "
              "(scan orders))");
}

TEST(PlannerSelectTest, GeneratedNamesCountExpandedColumns) {
    // The star expands to 3 columns, so the next unnamed item is the 4th.
    EXPECT_EQ(plan("SELECT *, oid + 1 FROM orders"),
              "(project (orders.oid orders.user_id orders.total (as (+ orders.oid 1) expr4)) "
              "(scan orders))");
}

TEST(PlannerSelectTest, StarOfAnUnknownTable) {
    EXPECT_EQ(errorAt("SELECT x.* FROM users"), "TableNotFound 1:8");
}

// ─── Joins ───────────────────────────────────────────────────────────────────

TEST(PlannerJoinTest, InnerJoin) {
    EXPECT_EQ(plan("SELECT name, total FROM users JOIN orders ON id = user_id"),
              "(project (users.name orders.total) "
              "(join (= users.id orders.user_id) (scan users) (scan orders)))");
}

TEST(PlannerJoinTest, ExplicitInnerKeyword) {
    EXPECT_EQ(plan("SELECT oid FROM users INNER JOIN orders ON id = user_id"),
              "(project (orders.oid) "
              "(join (= users.id orders.user_id) (scan users) (scan orders)))");
}

TEST(PlannerJoinTest, CrossJoin) {
    EXPECT_EQ(plan("SELECT id, oid FROM users CROSS JOIN orders"),
              "(project (users.id orders.oid) (cross-join (scan users) (scan orders)))");
}

TEST(PlannerJoinTest, CommaIsACrossJoin) {
    EXPECT_EQ(plan("SELECT id, oid FROM users, orders"),
              "(project (users.id orders.oid) (cross-join (scan users) (scan orders)))");
}

TEST(PlannerJoinTest, JoinsNestToTheLeftInWrittenOrder) {
    EXPECT_EQ(plan("SELECT name FROM users, orders, ledger"),
              "(project (users.name) (cross-join (cross-join (scan users) (scan orders)) "
              "(scan ledger)))");
}

TEST(PlannerJoinTest, MixedJoinKinds) {
    EXPECT_EQ(plan("SELECT oid FROM users JOIN orders ON id = user_id CROSS JOIN ledger"),
              "(project (orders.oid) (cross-join "
              "(join (= users.id orders.user_id) (scan users) (scan orders)) (scan ledger)))");
}

TEST(PlannerJoinTest, WhereSitsAboveTheJoins) {
    EXPECT_EQ(plan("SELECT oid FROM users, orders WHERE id = user_id AND total > 5.0"),
              "(project (orders.oid) (filter (and (= users.id orders.user_id) "
              "(> orders.total 5.0)) (cross-join (scan users) (scan orders))))");
}

TEST(PlannerJoinTest, JoinOutputIsLeftThenRight) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT * FROM users CROSS JOIN orders", catalog);
    ASSERT_NE(p, nullptr);
    const auto* join = p->childAt(0);
    ASSERT_EQ(join->kind, planner::LogicalPlanKind::Join);
    ASSERT_EQ(join->output().size(), 7u);
    EXPECT_EQ(join->output()[0].qualifier, "users");
    EXPECT_EQ(join->output()[3].name, "active");
    EXPECT_EQ(join->output()[4].qualifier, "orders");
    EXPECT_EQ(join->output()[4].name, "oid");
}

TEST(PlannerJoinTest, RelationIndexesFollowTheFromList) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT oid, id FROM users JOIN orders ON id = user_id", catalog);
    ASSERT_NE(p, nullptr);
    // oid is column 0 of the second table; id is column 0 of the first.
    EXPECT_EQ(p->output()[0].source->relation, 1u);
    EXPECT_EQ(p->output()[1].source->relation, 0u);
}

TEST(PlannerJoinTest, StarOverAJoinKeepsBothTablesColumns) {
    EXPECT_EQ(plan("SELECT * FROM orders CROSS JOIN profiles"),
              "(project (orders.oid orders.user_id orders.total profiles.id profiles.bio) "
              "(cross-join (scan orders) (scan profiles)))");
}

TEST(PlannerJoinTest, QualifiedStarPicksOneSide) {
    EXPECT_EQ(plan("SELECT profiles.* FROM orders CROSS JOIN profiles"),
              "(project (profiles.id profiles.bio) (cross-join (scan orders) (scan profiles)))");
}

// ─── Self-joins and aliases ──────────────────────────────────────────────────

TEST(PlannerJoinTest, SelfJoinWithAliases) {
    EXPECT_EQ(plan("SELECT a.id, b.id AS other FROM users a JOIN users b ON a.id < b.id"),
              "(project (a.id (as b.id other)) "
              "(join (< a.id b.id) (scan users a) (scan users b)))");
}

TEST(PlannerJoinTest, SelfJoinColumnsHaveDistinctRelations) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT a.id, b.id FROM users a, users b", catalog);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->output()[0].source->relation, 0u);
    EXPECT_EQ(p->output()[1].source->relation, 1u);
}

TEST(PlannerJoinTest, SelfJoinWithoutAliasesIsADuplicate) {
    EXPECT_EQ(errorAt("SELECT 1 FROM users, users"), "DuplicateAlias 1:22");
    EXPECT_EQ(errorMessage("SELECT 1 FROM users, users"),
              "'users' appears more than once in FROM; give one of them an alias");
}

TEST(PlannerJoinTest, AliasClashingWithAnotherTableName) {
    EXPECT_EQ(errorAt("SELECT 1 FROM users orders, orders"), "DuplicateAlias 1:29");
}

TEST(PlannerJoinTest, TwoTablesWithTheSameAlias) {
    EXPECT_EQ(errorAt("SELECT 1 FROM users x, orders x"), "DuplicateAlias 1:24");
}

TEST(PlannerJoinTest, TheSameTableUnderADifferentAliasIsFine) {
    EXPECT_EQ(plan("SELECT u.id FROM users u, users"),
              "(project (u.id) (cross-join (scan users u) (scan users)))");
}

// ─── Ambiguity ───────────────────────────────────────────────────────────────

TEST(PlannerJoinTest, AmbiguousUnqualifiedColumn) {
    EXPECT_EQ(errorAt("SELECT id FROM users, profiles"), "AmbiguousColumn 1:8");
    EXPECT_EQ(errorMessage("SELECT id FROM users, profiles"),
              "column 'id' is ambiguous: it exists in both 'users' and 'profiles'");
}

TEST(PlannerJoinTest, QualifyingRemovesTheAmbiguity) {
    EXPECT_EQ(plan("SELECT users.id, profiles.bio FROM users, profiles"),
              "(project (users.id profiles.bio) (cross-join (scan users) (scan profiles)))");
}

TEST(PlannerJoinTest, AmbiguityInWhereAndOn) {
    EXPECT_EQ(errorAt("SELECT bio FROM users, profiles WHERE id = 1"), "AmbiguousColumn 1:39");
    EXPECT_EQ(errorAt("SELECT bio FROM users JOIN profiles ON id = id"), "AmbiguousColumn 1:40");
}

TEST(PlannerJoinTest, AmbiguityInASelfJoin) {
    EXPECT_EQ(errorAt("SELECT id FROM users a, users b"), "AmbiguousColumn 1:8");
}

TEST(PlannerJoinTest, AUniqueColumnIsNotAmbiguous) {
    EXPECT_EQ(plan("SELECT bio, name FROM users, profiles"),
              "(project (profiles.bio users.name) (cross-join (scan users) (scan profiles)))");
}

// ─── ON scope ────────────────────────────────────────────────────────────────

TEST(PlannerJoinTest, OnMayNotReferenceALaterTable) {
    EXPECT_EQ(errorAt("SELECT 1 FROM users JOIN orders ON id = user_id JOIN ledger ON oid = amount "
                      "AND bogus = 1"),
              "ColumnNotFound 1:81");
    EXPECT_EQ(errorAt("SELECT 1 FROM users JOIN orders ON amount = 1 JOIN ledger ON id = id"),
              "ColumnNotFound 1:36");
}

TEST(PlannerJoinTest, OnSeesEarlierTables) {
    EXPECT_EQ(plan("SELECT oid FROM users JOIN orders ON id = user_id JOIN ledger ON oid = amount"),
              "(project (orders.oid) (join (= orders.oid ledger.amount) "
              "(join (= users.id orders.user_id) (scan users) (scan orders)) (scan ledger)))");
}

// ─── Errors: tables ──────────────────────────────────────────────────────────

TEST(PlannerSelectTest, UnknownTable) {
    EXPECT_EQ(errorAt("SELECT id FROM nope"), "TableNotFound 1:16");
    EXPECT_EQ(errorMessage("SELECT id FROM nope"), "no table named 'nope'");
}

TEST(PlannerSelectTest, UnknownJoinedTable) {
    EXPECT_EQ(errorAt("SELECT id FROM users JOIN nope ON 1 = 1"), "TableNotFound 1:27");
    EXPECT_EQ(errorAt("SELECT id FROM users, nope"), "TableNotFound 1:23");
}

TEST(PlannerSelectTest, TableNamesAreCaseSensitive) {
    EXPECT_EQ(errorAt("SELECT id FROM Users"), "TableNotFound 1:16");
}

// ─── Errors: WHERE / ON typing ───────────────────────────────────────────────

TEST(PlannerSelectTest, WhereMustBeBoolean) {
    EXPECT_EQ(errorAt("SELECT id FROM users WHERE id"), "TypeMismatch 1:28");
    EXPECT_EQ(errorMessage("SELECT id FROM users WHERE id + 1"),
              "WHERE must be a BOOLEAN expression, got INT32");
    EXPECT_EQ(errorAt("SELECT id FROM users WHERE 'x'"), "TypeMismatch 1:28");
}

TEST(PlannerSelectTest, OnMustBeBoolean) {
    EXPECT_EQ(errorAt("SELECT id FROM users JOIN orders ON id + user_id"), "TypeMismatch 1:40");
    EXPECT_EQ(errorMessage("SELECT id FROM users JOIN orders ON user_id"),
              "ON condition must be a BOOLEAN expression, got INT32");
}

TEST(PlannerSelectTest, BooleanColumnIsAValidWhere) {
    EXPECT_EQ(plan("SELECT id FROM users WHERE active"),
              "(project (users.id) (filter users.active (scan users)))");
}

TEST(PlannerSelectTest, ConstantTrueWhere) {
    EXPECT_EQ(plan("SELECT id FROM users WHERE TRUE"),
              "(project (users.id) (filter true (scan users)))");
}

TEST(PlannerSelectTest, TypeErrorInTheSelectList) {
    EXPECT_EQ(errorAt("SELECT name * 2 FROM users"), "TypeMismatch 1:13");
}

// ─── Catalog use ─────────────────────────────────────────────────────────────

TEST(PlannerSelectTest, EachTableIsLookedUpOnce) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT a.id FROM users a JOIN users b ON a.id = b.id, orders", catalog);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(catalog.lookups["users"], 1);
    EXPECT_EQ(catalog.lookups["orders"], 1);
}

TEST(PlannerSelectTest, TheBinderKeepsNoStateBetweenStatements) {
    FakeCatalog catalog;
    planOrNull("SELECT id FROM users", catalog);
    planOrNull("SELECT id FROM users", catalog);
    EXPECT_EQ(catalog.lookups["users"], 2);
}

TEST(PlannerSelectTest, AFailingCatalogIsReportedAsACatalogError) {
    FakeCatalog catalog;
    catalog.failWith(storage::Error::catalogCorrupted("boom"));
    EXPECT_EQ(plan("SELECT id FROM users", catalog), "ERROR Catalog 1:16: boom");
}

TEST(PlannerSelectTest, ParseErrorsDoNotReachThePlanner) {
    EXPECT_EQ(plan("SELECT FROM users").substr(0, 11), "PARSE ERROR");
}

// ─── GROUP BY and aggregates ─────────────────────────────────────────────────

TEST(PlannerSelectTest, GroupByPlanShape) {
    EXPECT_EQ(plan("SELECT id, COUNT(*) FROM users GROUP BY id"),
              "(project (users.id (as agg0 expr2)) "
              "(aggregate (keys users.id) (aggs (count *)) (scan users)))");
}

TEST(PlannerSelectTest, WhereGoesBelowAndHavingAboveTheAggregate) {
    EXPECT_EQ(plan("SELECT name FROM users WHERE id > 1 GROUP BY name HAVING MAX(balance) > 5"),
              "(project (users.name) (filter (> agg0 5) (aggregate (keys users.name) "
              "(aggs (max users.balance)) (filter (> users.id 1) (scan users)))))");
}

TEST(PlannerSelectTest, KeylessAggregate) {
    EXPECT_EQ(plan("SELECT COUNT(*) AS n FROM users"),
              "(project ((as agg0 n)) (aggregate (keys) (aggs (count *)) (scan users)))");
}

TEST(PlannerSelectTest, EqualAggregatesAndKeysAreShared) {
    EXPECT_EQ(plan("SELECT SUM(balance), sum(balance) + 1, id + 1 FROM users GROUP BY id + 1, id + 1"),
              "(project ((as agg0 expr1) (as (+ agg0 1) expr2) (as key0 expr3)) "
              "(aggregate (keys (+ users.id 1)) (aggs (sum users.balance)) (scan users)))");
}

TEST(PlannerSelectTest, AggregateResultTypes) {
    FakeCatalog catalog;
    auto        p = planOrNull("SELECT COUNT(*), SUM(id), SUM(balance), AVG(id), MIN(name), "
                               "MAX(id) FROM users", catalog);
    ASSERT_NE(p, nullptr);
    const auto& out = p->output();
    ASSERT_EQ(out.size(), 6u);
    EXPECT_EQ(out[0].type, ColumnType::INT64);
    EXPECT_EQ(out[1].type, ColumnType::INT64);
    EXPECT_EQ(out[2].type, ColumnType::DOUBLE);
    EXPECT_EQ(out[3].type, ColumnType::DOUBLE);
    EXPECT_EQ(out[4].type, ColumnType::VARCHAR);
    EXPECT_EQ(out[4].length, 32u);
    EXPECT_EQ(out[5].type, ColumnType::INT32);
}

TEST(PlannerSelectTest, GroupByErrorsAreLocated) {
    EXPECT_EQ(errorAt("SELECT name, COUNT(*) FROM users"), "TypeMismatch 1:8");
    EXPECT_EQ(errorAt("SELECT id FROM users WHERE COUNT(*) > 1"), "Unsupported 1:28");
    EXPECT_EQ(errorAt("SELECT SUM(name) FROM users"), "TypeMismatch 1:8");
    EXPECT_EQ(errorAt("SELECT MEDIAN(id) FROM users"), "Unsupported 1:8");
    EXPECT_EQ(errorAt("SELECT id FROM users GROUP BY id HAVING name = 'x'"), "TypeMismatch 1:41");
    EXPECT_EQ(errorAt("SELECT id FROM users JOIN orders ON COUNT(*) > 1"), "Unsupported 1:37");
    EXPECT_EQ(errorAt("SELECT id FROM users GROUP BY missing"), "ColumnNotFound 1:31");
}
