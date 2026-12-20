// tests/planner/optimizer_test.cpp
#include <gtest/gtest.h>

#include "planner/logical_optimizer.h"
#include "planner_test_util.h"

using namespace planner_test;

namespace {

// Plans `sql`, runs the standard optimiser and renders the result.
std::string optimized(const std::string& sql) {
    FakeCatalog catalog;
    auto        plan = planOrNull(sql, catalog);
    if (plan == nullptr) {
        return "PLAN FAILED";
    }
    return planner::toString(*planner::optimizeLogical(std::move(plan)));
}

std::string withRule(const planner::OptimizerRule& rule, const std::string& sql) {
    FakeCatalog catalog;
    auto        plan = planOrNull(sql, catalog);
    if (plan == nullptr) {
        return "PLAN FAILED";
    }
    return planner::toString(*rule.apply(std::move(plan)));
}

std::string predicatePushdown(const std::string& sql) {
    return withRule(planner::PredicatePushdown{}, sql);
}


// (sort ((users.id asc) (users.name desc)) (scan users)), optionally under a filter
// `users.id > 1`. Sort is not reachable from SQL yet, so the tree is built by hand.
planner::LogicalPlanRef sortedUsers(bool filter_above) {
    FakeCatalog catalog;
    auto        select = planOrNull("SELECT id FROM users WHERE id > 1", catalog);
    auto        filter = std::move(select->releaseChildren()[0]);
    auto        predicate = std::move(static_cast<planner::LogicalFilter&>(*filter).predicate);
    auto        scan      = std::move(filter->releaseChildren()[0]);

    std::vector<planner::LogicalSortKey> keys;
    for (std::size_t i = 0; i < 2; ++i) {
        const planner::LogicalColumn& c = scan->output()[i];
        keys.push_back(planner::LogicalSortKey{
            std::make_unique<planner::LogicalColumnRef>(*c.source, c.qualifier, c.name, c.type,
                                                        c.length),
            i == 0});
    }
    planner::LogicalPlanRef sort =
        std::make_unique<planner::LogicalSort>(std::move(scan), std::move(keys));
    if (filter_above) {
        return std::make_unique<planner::LogicalFilter>(std::move(sort), std::move(predicate));
    }
    return sort;
}

} // namespace

// ─── Sort ────────────────────────────────────────────────────────────────────

TEST(SortLogicalPlanTest, RendersKeysAndDirections) {
    auto plan = sortedUsers(false);
    EXPECT_EQ(planner::toString(*plan), "(sort ((users.id asc) (users.name desc)) (scan users))");
}

TEST(SortLogicalPlanTest, PredicatePushdownSinksAFilterBelowASort) {
    EXPECT_EQ(planner::toString(*planner::PredicatePushdown{}.apply(sortedUsers(true))),
              "(sort ((users.id asc) (users.name desc)) (filter (> users.id 1) (scan users)))");
}

// ─── Predicate pushdown ──────────────────────────────────────────────────────

TEST(PredicatePushdownTest, SingleTableFilterStaysOverItsScan) {
    EXPECT_EQ(predicatePushdown("SELECT name FROM users WHERE id > 1"),
              "(project (users.name) (filter (> users.id 1) (scan users)))");
}

TEST(PredicatePushdownTest, NoFilterIsUnchanged) {
    EXPECT_EQ(predicatePushdown("SELECT id FROM users"), "(project (users.id) (scan users))");
}

TEST(PredicatePushdownTest, SingleSidePredicatesSinkBelowTheJoin) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users CROSS JOIN orders "
                                "WHERE users.active AND orders.total > 10"),
              "(project (users.id) (cross-join (filter users.active (scan users)) "
              "(filter (> orders.total 10) (scan orders))))");
}

TEST(PredicatePushdownTest, CrossTablePredicateTurnsACrossJoinIntoAnInnerJoin) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users, orders "
                                "WHERE users.id = orders.user_id"),
              "(project (users.id) (join (= users.id orders.user_id) (scan users) (scan orders)))");
}

TEST(PredicatePushdownTest, MixedConjunctsAreSplitUp) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users, orders "
                                "WHERE users.id = orders.user_id AND orders.total > 10 "
                                "AND users.active"),
              "(project (users.id) (join (= users.id orders.user_id) "
              "(filter users.active (scan users)) (filter (> orders.total 10) (scan orders))))");
}

TEST(PredicatePushdownTest, OrIsNotSplit) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users, orders "
                                "WHERE users.active OR orders.total > 10"),
              "(project (users.id) (join (or users.active (> orders.total 10)) "
              "(scan users) (scan orders)))");
}

TEST(PredicatePushdownTest, OrOverOneSideStillSinks) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users, orders "
                                "WHERE users.active OR users.id = 1"),
              "(project (users.id) (cross-join "
              "(filter (or users.active (= users.id 1)) (scan users)) (scan orders)))");
}

TEST(PredicatePushdownTest, OnConditionConjunctsSinkToo) {
    FakeCatalog catalog;
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users JOIN orders "
                                "ON users.id = orders.user_id AND orders.total > 10"),
              "(project (users.id) (join (= users.id orders.user_id) (scan users) "
              "(filter (> orders.total 10) (scan orders))))");
}

TEST(PredicatePushdownTest, ThreeWayJoinPlacesEachPredicateAtTheLowestJoin) {
    EXPECT_EQ(predicatePushdown("SELECT users.id FROM users, orders, profiles "
                                "WHERE users.id = orders.user_id AND users.id = profiles.id "
                                "AND orders.total > 5"),
              "(project (users.id) (join (= users.id profiles.id) "
              "(join (= users.id orders.user_id) (scan users) "
              "(filter (> orders.total 5) (scan orders))) (scan profiles)))");
}

TEST(PredicatePushdownTest, SelfJoinKeepsTheTwoRelationsApart) {
    EXPECT_EQ(predicatePushdown("SELECT a.id FROM users a, users b "
                                "WHERE a.id = b.id AND a.active"),
              "(project (a.id) (join (= a.id b.id) (filter a.active (scan users a)) "
              "(scan users b)))");
}

TEST(PredicatePushdownTest, ConstantPredicateIsNotLost) {
    EXPECT_EQ(predicatePushdown("SELECT id FROM users WHERE 1 = 1"),
              "(project (users.id) (filter (= 1 1) (scan users)))");
}

TEST(PredicatePushdownTest, DeleteAndUpdateKeepTheirShape) {
    EXPECT_EQ(predicatePushdown("DELETE FROM users WHERE id = 1"),
              "(delete users (filter (= users.id 1) (scan users)))");
    EXPECT_EQ(predicatePushdown("UPDATE users SET balance = 0 WHERE id = 1"),
              "(update users (set balance 0.0) (filter (= users.id 1) (scan users)))");
}

TEST(PredicatePushdownTest, DdlAndInsertAreUntouched) {
    EXPECT_EQ(predicatePushdown("DROP TABLE users"), "(drop-table users)");
    EXPECT_EQ(predicatePushdown("INSERT INTO profiles VALUES (1, 'x')"),
              "(insert profiles (row 1 'x'))");
}

TEST(PredicatePushdownTest, IsIdempotent) {
    const std::string sql = "SELECT users.id FROM users, orders "
                            "WHERE users.id = orders.user_id AND orders.total > 10";
    FakeCatalog       catalog;
    auto              once  = planner::PredicatePushdown{}.apply(planOrNull(sql, catalog));
    const std::string first = planner::toString(*once);
    auto              twice = planner::PredicatePushdown{}.apply(std::move(once));
    EXPECT_EQ(planner::toString(*twice), first);
}

// ─── Projection pushdown ─────────────────────────────────────────────────────

TEST(ProjectionPushdownTest, PlanWithoutAJoinIsUnchanged) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{}, "SELECT name FROM users WHERE id > 1"),
              "(project (users.name) (filter (> users.id 1) (scan users)))");
}

TEST(ProjectionPushdownTest, JoinInputsAreNarrowedToWhatIsRead) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{},
                       "SELECT users.name FROM users JOIN orders ON users.id = orders.user_id"),
              "(project (users.name) (join (= users.id orders.user_id) "
              "(project (users.id users.name) (scan users)) "
              "(project (orders.user_id) (scan orders))))");
}

TEST(ProjectionPushdownTest, AnInputThatIsNeededInFullIsNotWrapped) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{},
                       "SELECT profiles.id, profiles.bio, users.id FROM users "
                       "JOIN profiles ON users.id = profiles.id"),
              "(project (profiles.id profiles.bio users.id) (join (= users.id profiles.id) "
              "(project (users.id) (scan users)) (scan profiles)))");
}

TEST(ProjectionPushdownTest, NoColumnsNeededKeepsOne) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{}, "SELECT 1 AS one FROM users, orders"),
              "(project ((as 1 one)) (cross-join (project (users.id) (scan users)) "
              "(project (orders.oid) (scan orders))))");
}

TEST(ProjectionPushdownTest, DistinctNeedsItsChildsColumns) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{},
                       "SELECT DISTINCT users.name FROM users, orders"),
              "(distinct (project (users.name) (cross-join (project (users.name) (scan users)) "
              "(project (orders.oid) (scan orders)))))");
}

TEST(ProjectionPushdownTest, DmlIsNeverNarrowed) {
    EXPECT_EQ(withRule(planner::ProjectionPushdown{}, "DELETE FROM users WHERE id = 1"),
              "(delete users (filter (= users.id 1) (scan users)))");
}

TEST(ProjectionPushdownTest, IsIdempotent) {
    const std::string sql = "SELECT users.name FROM users JOIN orders ON users.id = orders.user_id";
    FakeCatalog       catalog;
    auto              once  = planner::ProjectionPushdown{}.apply(planOrNull(sql, catalog));
    const std::string first = planner::toString(*once);
    auto              twice = planner::ProjectionPushdown{}.apply(std::move(once));
    EXPECT_EQ(planner::toString(*twice), first);
}

// ─── The standard pipeline ───────────────────────────────────────────────────

TEST(LogicalOptimizerTest, PushesPredicatesThenNarrowsInputs) {
    EXPECT_EQ(optimized("SELECT users.name FROM users, orders "
                        "WHERE users.id = orders.user_id AND users.active AND orders.total > 10"),
              "(project (users.name) (join (= users.id orders.user_id) "
              "(project (users.id users.name) (filter users.active (scan users))) "
              "(project (orders.user_id) (filter (> orders.total 10) (scan orders)))))");
}

TEST(LogicalOptimizerTest, KeepsTheOutputColumns) {
    FakeCatalog catalog;
    const std::string sql = "SELECT users.name AS n, orders.total FROM users, orders "
                            "WHERE users.id = orders.user_id AND orders.total > 10";
    auto before = planOrNull(sql, catalog);
    std::vector<std::string> expected;
    for (const auto& column : before->output()) {
        expected.push_back(column.qualifier + "." + column.name);
    }
    auto after = planner::optimizeLogical(std::move(before));
    ASSERT_EQ(after->output().size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(after->output()[i].qualifier + "." + after->output()[i].name, expected[i]);
    }
}

TEST(LogicalOptimizerTest, StandardPipelineIsIdempotent) {
    const std::string sql = "SELECT users.name FROM users, orders, profiles "
                            "WHERE users.id = orders.user_id AND users.id = profiles.id "
                            "AND orders.total > 10";
    FakeCatalog       catalog;
    auto              once  = planner::optimizeLogical(planOrNull(sql, catalog));
    const std::string first = planner::toString(*once);
    auto              twice = planner::optimizeLogical(std::move(once));
    EXPECT_EQ(planner::toString(*twice), first);
}

TEST(LogicalOptimizerTest, CustomPipelineRunsRulesInOrder) {
    planner::LogicalOptimizer optimizer;
    optimizer.addRule(std::make_unique<planner::PredicatePushdown>());
    FakeCatalog catalog;
    auto        plan = optimizer.optimize(planOrNull(
        "SELECT users.id FROM users, orders WHERE users.id = orders.user_id", catalog));
    EXPECT_EQ(planner::toString(*plan),
              "(project (users.id) (join (= users.id orders.user_id) (scan users) (scan orders)))");
}

TEST(SortLogicalPlanTest, ProjectionPushdownKeepsTheSortKeyColumns) {
    FakeCatalog catalog;
    auto        select = planOrNull("SELECT users.balance FROM users, orders "
                                    "WHERE users.id = orders.user_id", catalog);
    auto        join   = std::move(select->releaseChildren()[0]);

    // ORDER BY orders.total: a column the projection above does not output.
    const planner::LogicalColumn* total = nullptr;
    const planner::LogicalColumn* balance = nullptr;
    for (const planner::LogicalColumn& c : join->output()) {
        if (c.name == "total") total = &c;
        if (c.name == "balance") balance = &c;
    }
    ASSERT_NE(total, nullptr);
    ASSERT_NE(balance, nullptr);

    std::vector<planner::LogicalSortKey> keys;
    keys.push_back(planner::LogicalSortKey{
        std::make_unique<planner::LogicalColumnRef>(*total->source, total->qualifier, total->name,
                                                    total->type, total->length),
        true});
    std::vector<planner::LogicalExprRef> exprs;
    exprs.push_back(std::make_unique<planner::LogicalColumnRef>(
        *balance->source, balance->qualifier, balance->name, balance->type, balance->length));

    auto sort = std::make_unique<planner::LogicalSort>(std::move(join), std::move(keys));
    planner::LogicalPlanRef project = std::make_unique<planner::LogicalProject>(
        std::move(sort), std::move(exprs), std::vector<std::string>{"balance"});

    const std::string text =
        planner::toString(*planner::ProjectionPushdown{}.apply(std::move(project)));
    // The sort key survives on the orders side, even though nothing above reads it.
    EXPECT_NE(text.find("orders.total"), std::string::npos) << text;
    EXPECT_NE(text.find("(sort ((orders.total asc))"), std::string::npos) << text;
    EXPECT_NE(text.find("(project (orders.user_id orders.total) (scan orders))"),
              std::string::npos) << text;
}

// ─── Aggregate ───────────────────────────────────────────────────────────────

TEST(OptimizerAggregateTest, WherePushesBelowTheAggregateButHavingStaysAbove) {
    EXPECT_EQ(optimized("SELECT u.name, COUNT(*) FROM users u, orders o WHERE u.id = o.user_id "
                        "AND u.active GROUP BY u.name HAVING COUNT(*) > 1"),
              "(project (u.name (as agg0 expr2)) (filter (> agg0 1) (aggregate (keys u.name) "
              "(aggs (count *)) (join (= u.id o.user_id) "
              "(project (u.id u.name) (filter u.active (scan users u))) "
              "(project (o.user_id) (scan orders o))))))");
}

TEST(OptimizerAggregateTest, PredicateIsNotPushedThroughTheAggregate) {
    EXPECT_EQ(predicatePushdown("SELECT id FROM users GROUP BY id HAVING MAX(balance) > 1"),
              "(project (users.id) (filter (> agg0 1) (aggregate (keys users.id) "
              "(aggs (max users.balance)) (scan users))))");
}

TEST(OptimizerAggregateTest, ProjectionPushdownLeavesTheAggregateInputAlone) {
    EXPECT_EQ(optimized("SELECT name, SUM(balance) FROM users GROUP BY name"),
              "(project (users.name (as agg0 expr2)) (aggregate (keys users.name) "
              "(aggs (sum users.balance)) (scan users)))");
}
