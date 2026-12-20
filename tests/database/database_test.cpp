// tests/database/database_test.cpp
//
// db::Database is the whole SQL pipeline behind one call; these check what it reports,
// not how the engine computes it (the planner and executor suites do that).
#include <gtest/gtest.h>

#include "database/database.h"

#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

class DatabaseTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("dabbadb_database_test_" +
                std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        reopen();
    }

    void TearDown() override {
        db_.reset();
        fs::remove_all(dir_);
    }

    void reopen(std::size_t max_rows = 5000) {
        db_.reset();
        db::Database::Options options;
        options.data_dir        = dir_;
        options.max_result_rows = max_rows;
        auto opened             = db::Database::open(options);
        ASSERT_TRUE(opened.isOk()) << opened.error().message;
        db_ = opened.take();
    }

    db::QueryResult ok(const std::string& sql) {
        auto outcome = db_->execute(sql);
        const auto* result = std::get_if<db::QueryResult>(&outcome);
        EXPECT_NE(result, nullptr) << sql << ": "
                                   << (result ? "" : std::get<db::QueryError>(outcome).message);
        return result ? *result : db::QueryResult{};
    }

    db::QueryError fails(const std::string& sql) {
        auto outcome = db_->execute(sql);
        const auto* error = std::get_if<db::QueryError>(&outcome);
        EXPECT_NE(error, nullptr) << sql << " unexpectedly succeeded";
        return error ? *error : db::QueryError{};
    }

    fs::path                      dir_;
    std::unique_ptr<db::Database> db_;
};

TEST_F(DatabaseTest, CreateInsertSelect) {
    auto created = ok("CREATE TABLE t (id INT, name VARCHAR(10))");
    EXPECT_EQ(created.command_tag, "CREATE TABLE");
    EXPECT_TRUE(created.columns.empty());

    auto inserted = ok("INSERT INTO t VALUES (1, 'a'), (2, 'b')");
    EXPECT_EQ(inserted.command_tag, "INSERT");
    EXPECT_EQ(inserted.rows_affected, 2);
    EXPECT_TRUE(inserted.rows.empty());

    auto selected = ok("SELECT id, name FROM t WHERE id > 1");
    EXPECT_EQ(selected.command_tag, "SELECT");
    ASSERT_EQ(selected.columns.size(), 2u);
    EXPECT_EQ(selected.columns[0].name, "id");
    EXPECT_EQ(selected.columns[1].name, "name");
    ASSERT_EQ(selected.rows.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(selected.rows[0].get(0)), 2);
    EXPECT_EQ(std::get<std::string>(selected.rows[0].get(1)), "b");
    EXPECT_EQ(selected.total_rows, 1u);
    EXPECT_FALSE(selected.truncated);
    EXPECT_GE(selected.elapsed_ms, 0.0);
}

TEST_F(DatabaseTest, UpdateAndDeleteReportAffectedRows) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1), (2), (3)");

    auto updated = ok("UPDATE t SET id = id + 10 WHERE id >= 2");
    EXPECT_EQ(updated.command_tag, "UPDATE");
    EXPECT_EQ(updated.rows_affected, 2);

    auto deleted = ok("DELETE FROM t WHERE id = 1");
    EXPECT_EQ(deleted.command_tag, "DELETE");
    EXPECT_EQ(deleted.rows_affected, 1);

    EXPECT_EQ(ok("SELECT * FROM t").rows.size(), 2u);
}

TEST_F(DatabaseTest, StatementWithNothingToRunSucceeds) {
    ok("CREATE TABLE t (id INT)");
    auto again = ok("CREATE TABLE IF NOT EXISTS t (id INT)");
    EXPECT_EQ(again.command_tag, "CREATE TABLE");
    EXPECT_EQ(again.rows_affected, 0);
}

TEST_F(DatabaseTest, ParseErrorCarriesPosition) {
    auto error = fails("SELECT *\nFORM t");
    EXPECT_EQ(error.stage, db::Stage::Parse);
    ASSERT_TRUE(error.pos.has_value());
    EXPECT_EQ(error.pos->line, 2u);
    EXPECT_GE(error.pos->column, 1u);
    EXPECT_FALSE(error.message.empty());
}

TEST_F(DatabaseTest, BindErrorNamesTheKindAndPosition) {
    auto error = fails("SELECT * FROM missing");
    EXPECT_EQ(error.stage, db::Stage::Bind);
    EXPECT_EQ(error.code, "TableNotFound");
    ASSERT_TRUE(error.pos.has_value());
    EXPECT_EQ(error.pos->line, 1u);
    EXPECT_EQ(error.pos->column, 15u);
}

TEST_F(DatabaseTest, UnsupportedStatementFailsInThePlanStage) {
    ok("CREATE TABLE t (id INT)");
    EXPECT_EQ(fails("DROP TABLE t").stage, db::Stage::Plan);
}

TEST_F(DatabaseTest, FailedStatementLeavesTheDatabaseUsable) {
    ok("CREATE TABLE t (id INT)");
    fails("INSERT INTO t VALUES ('not a number')");
    fails("garbage");
    ok("INSERT INTO t VALUES (1)");
    EXPECT_EQ(ok("SELECT * FROM t").rows.size(), 1u);
}

TEST_F(DatabaseTest, LargeResultIsTruncatedAndSaysSo) {
    reopen(/*max_rows=*/3);
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1), (2), (3), (4), (5)");

    auto selected = ok("SELECT * FROM t");
    EXPECT_EQ(selected.rows.size(), 3u);
    EXPECT_EQ(selected.total_rows, 5u);
    EXPECT_TRUE(selected.truncated);
}

TEST_F(DatabaseTest, DataSurvivesReopen) {
    ok("CREATE TABLE t (id INT, name VARCHAR(10))");
    ok("INSERT INTO t VALUES (7, 'seven')");

    reopen();

    auto selected = ok("SELECT * FROM t");
    ASSERT_EQ(selected.rows.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(selected.rows[0].get(0)), 7);
}

TEST_F(DatabaseTest, DescribeTablesListsColumns) {
    ok("CREATE TABLE a (x INT, y VARCHAR(5))");
    ok("CREATE TABLE b (z DOUBLE)");

    auto tables = db_->describeTables();
    ASSERT_TRUE(tables.isOk());
    ASSERT_EQ(tables.value().size(), 2u);

    const catalog::TableInfo* a = nullptr;
    for (const auto& table : tables.value()) {
        if (table.table_name == "a") a = &table;
    }
    ASSERT_NE(a, nullptr);
    ASSERT_EQ(a->columns.size(), 2u);
    EXPECT_EQ(a->columns[1].name, "y");
    EXPECT_EQ(a->columns[1].length, 5u);
}

TEST_F(DatabaseTest, GroupByAndAggregates) {
    ok("CREATE TABLE t (g INT, v INT)");
    ok("INSERT INTO t VALUES (1, 10), (2, 20), (1, 30), (3, 5)");

    auto grouped = ok("SELECT g, COUNT(*) AS n, SUM(v) AS s FROM t GROUP BY g HAVING COUNT(*) > 1");
    ASSERT_EQ(grouped.columns.size(), 3u);
    EXPECT_EQ(grouped.columns[1].name, "n");
    ASSERT_EQ(grouped.rows.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(grouped.rows[0].get(0)), 1);
    EXPECT_EQ(std::get<int64_t>(grouped.rows[0].get(1)), 2);
    EXPECT_EQ(std::get<int64_t>(grouped.rows[0].get(2)), 40);

    auto total = ok("SELECT COUNT(*) FROM t");
    ASSERT_EQ(total.rows.size(), 1u);
    EXPECT_EQ(std::get<int64_t>(total.rows[0].get(0)), 4);
}

TEST_F(DatabaseTest, SecondOpenOfTheSameDirectoryIsRefused) {
    db::Database::Options options;
    options.data_dir = dir_;
    auto second      = db::Database::open(options);
    ASSERT_TRUE(second.isErr());
    EXPECT_NE(second.error().message.find("already open"), std::string::npos);
}

TEST_F(DatabaseTest, ConcurrentStatementsAreSerialized) {
    ok("CREATE TABLE t (id INT)");

    constexpr int THREADS = 4;
    constexpr int PER     = 25;
    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < PER; ++i) {
                auto outcome = db_->execute("INSERT INTO t VALUES (" + std::to_string(t * 1000 + i) + ")");
                EXPECT_TRUE(db::isOk(outcome));
            }
        });
    }
    for (auto& thread : threads) thread.join();

    EXPECT_EQ(ok("SELECT * FROM t").rows.size(), static_cast<std::size_t>(THREADS * PER));
}

} // namespace
