// tests/transaction/transaction_test.cpp
//
// Transactions through db::Database: sessions, autocommit, rollback, repeatable read,
// transactional CREATE TABLE, undo spilling and concurrent clients.
#include <gtest/gtest.h>

#include "database/database.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

class TransactionTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("dabbadb_transaction_test_" +
                std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        reopen();
    }
    void TearDown() override {
        db_.reset();
        fs::remove_all(dir_);
    }

    void reopen(std::chrono::milliseconds timeout = 300ms, std::size_t undo_threshold = 8 * 1024 * 1024) {
        db_.reset();
        db::Database::Options options;
        options.data_dir              = dir_;
        options.lock_timeout          = timeout;
        options.undo_memory_threshold = undo_threshold;
        auto opened                   = db::Database::open(options);
        ASSERT_TRUE(opened.isOk()) << opened.error().message;
        db_ = opened.take();
    }

    db::QueryResult ok(const std::string& sql, uint64_t txn = 0) {
        auto outcome       = db_->execute(sql, txn);
        const auto* result = std::get_if<db::QueryResult>(&outcome);
        EXPECT_NE(result, nullptr) << sql << ": " << (result ? "" : std::get<db::QueryError>(outcome).message);
        return result ? *result : db::QueryResult{};
    }
    db::QueryError fails(const std::string& sql, uint64_t txn = 0) {
        auto outcome      = db_->execute(sql, txn);
        const auto* error = std::get_if<db::QueryError>(&outcome);
        EXPECT_NE(error, nullptr) << sql << " unexpectedly succeeded";
        return error ? *error : db::QueryError{};
    }
    uint64_t begin() {
        auto result = ok("BEGIN TRANSACTION");
        EXPECT_NE(result.transaction_id, 0u);
        EXPECT_EQ(result.transaction_state, "active");
        return result.transaction_id;
    }
    int64_t count(const std::string& table, uint64_t txn = 0) {
        return std::get<int64_t>(ok("SELECT COUNT(*) FROM " + table, txn).rows.at(0).get(0));
    }
    std::vector<int32_t> ids(const std::string& sql, uint64_t txn = 0) {
        std::vector<int32_t> out;
        for (const auto& row : ok(sql, txn).rows) out.push_back(std::get<int32_t>(row.get(0)));
        std::sort(out.begin(), out.end()); // ORDER BY is not supported by the engine
        return out;
    }
    std::size_t spillFiles() {
        std::size_t n = 0;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir_ / "tmp", ec)) {
            (void)entry;
            ++n;
        }
        return n;
    }

    fs::path                      dir_;
    std::unique_ptr<db::Database> db_;
};

using Ids = std::vector<int32_t>;

// ---- sessions ---------------------------------------------------------------

TEST_F(TransactionTest, EachStatementIsItsOwnTransactionWithAFreshId) {
    ok("CREATE TABLE t (id INT)");
    auto a = ok("INSERT INTO t VALUES (1)");
    auto b = ok("INSERT INTO t VALUES (2)");
    EXPECT_NE(a.transaction_id, 0u);
    EXPECT_NE(b.transaction_id, 0u);
    EXPECT_NE(a.transaction_id, b.transaction_id);
    EXPECT_EQ(a.transaction_state, "committed");
    // The autocommit transaction is over: its id is no longer usable.
    EXPECT_EQ(fails("SELECT * FROM t", a.transaction_id).code, "InvalidTransaction");
}

TEST_F(TransactionTest, BeginCommitLifecycle) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    auto inserted = ok("INSERT INTO t VALUES (1)", txn);
    EXPECT_EQ(inserted.transaction_id, txn);
    EXPECT_EQ(inserted.transaction_state, "active");
    auto committed = ok("COMMIT", txn);
    EXPECT_EQ(committed.command_tag, "COMMIT");
    EXPECT_EQ(committed.transaction_state, "committed");
    EXPECT_EQ(count("t"), 1);
    EXPECT_EQ(fails("SELECT * FROM t", txn).code, "InvalidTransaction");
    EXPECT_EQ(fails("COMMIT", txn).code, "InvalidTransaction");
}

TEST_F(TransactionTest, EndTransactionAndShortFormsAreAccepted) {
    ok("CREATE TABLE t (id INT)");
    uint64_t one = ok("BEGIN").transaction_id;
    ok("INSERT INTO t VALUES (1)", one);
    ok("END TRANSACTION", one);
    uint64_t two = ok("BEGIN TRANSACTION").transaction_id;
    ok("INSERT INTO t VALUES (2)", two);
    ok("END", two);
    uint64_t three = ok("begin").transaction_id;
    ok("INSERT INTO t VALUES (3)", three);
    ok("rollback transaction", three);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1, 2}));
}

TEST_F(TransactionTest, TransactionIdsAreUniqueAcrossSessions) {
    uint64_t a = begin();
    uint64_t b = begin();
    EXPECT_NE(a, b);
    ok("COMMIT", a);
    ok("COMMIT", b);
}

TEST_F(TransactionTest, BadIdsAndMisplacedControlStatements) {
    EXPECT_EQ(fails("COMMIT").code, "NoTransaction");
    EXPECT_EQ(fails("ROLLBACK").code, "NoTransaction");
    EXPECT_EQ(fails("SELECT 1", 987654321).code, "InvalidTransaction");
    EXPECT_EQ(fails("COMMIT", 987654321).code, "InvalidTransaction");

    uint64_t txn = begin();
    auto nested  = fails("BEGIN", txn);
    EXPECT_EQ(nested.code, "NestedTransaction");
    // A refused statement aborts the whole transaction.
    EXPECT_EQ(fails("COMMIT", txn).code, "InvalidTransaction");
}

TEST_F(TransactionTest, ReadOnlyTransactionsAndEmptyTransactionsCommit) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t empty = begin();
    ok("COMMIT", empty);
    uint64_t reader = begin();
    EXPECT_EQ(count("t", reader), 1);
    ok("COMMIT", reader);
}

// ---- rollback ----------------------------------------------------------------

TEST_F(TransactionTest, RollbackUndoesInsertUpdateAndDelete) {
    ok("CREATE TABLE t (id INT, name VARCHAR(60))");
    ok("INSERT INTO t VALUES (1, 'one'), (2, 'two'), (3, 'three')");

    uint64_t txn = begin();
    ok("INSERT INTO t VALUES (4, 'four')", txn);
    EXPECT_EQ(ok("UPDATE t SET name = 'a much longer replacement value' WHERE id = 1", txn).rows_affected, 1);
    EXPECT_EQ(ok("UPDATE t SET name = 'x' WHERE id = 2", txn).rows_affected, 1); // shrinks the row
    EXPECT_EQ(ok("DELETE FROM t WHERE id = 3", txn).rows_affected, 1);
    EXPECT_EQ(ids("SELECT id FROM t", txn), (Ids{1, 2, 4}));

    auto rolled = ok("ROLLBACK", txn);
    EXPECT_EQ(rolled.command_tag, "ROLLBACK");
    EXPECT_EQ(rolled.transaction_state, "aborted");

    auto rows = ok("SELECT id, name FROM t").rows;
    ASSERT_EQ(rows.size(), 3u);
    std::map<int32_t, std::string> by_id;
    for (const auto& row : rows) by_id[std::get<int32_t>(row.get(0))] = std::get<std::string>(row.get(1));
    EXPECT_EQ(by_id, (std::map<int32_t, std::string>{{1, "one"}, {2, "two"}, {3, "three"}}));
    EXPECT_EQ(fails("SELECT * FROM t", txn).code, "InvalidTransaction");
}

TEST_F(TransactionTest, RollbackRestoresRowsThatWereChangedSeveralTimes) {
    ok("CREATE TABLE t (id INT, v INT)");
    ok("INSERT INTO t VALUES (1, 10)");
    uint64_t txn = begin();
    for (int i = 0; i < 5; ++i) ok("UPDATE t SET v = v + 1", txn);
    ok("DELETE FROM t", txn);
    ok("INSERT INTO t VALUES (1, 99)", txn);
    ok("ROLLBACK", txn);
    auto rows = ok("SELECT v FROM t").rows;
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(std::get<int32_t>(rows[0].get(0)), 10);
}

TEST_F(TransactionTest, CommittedChangesSurviveALaterRollbackOfAnotherTransaction) {
    ok("CREATE TABLE t (id INT)");
    uint64_t a = begin();
    uint64_t b = begin();
    ok("INSERT INTO t VALUES (1)", a); // same page as b's rows
    ok("INSERT INTO t VALUES (2)", b);
    ok("COMMIT", b);
    ok("ROLLBACK", a);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{2}));
}

TEST_F(TransactionTest, AFailingStatementRollsBackTheWholeTransaction) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("INSERT INTO t VALUES (1)", txn);
    auto error = fails("SELECT * FROM missing_table", txn);
    EXPECT_EQ(error.transaction_id, txn);
    EXPECT_EQ(error.transaction_state, "aborted");
    // The id is dead and the earlier insert is gone.
    EXPECT_EQ(fails("INSERT INTO t VALUES (2)", txn).code, "InvalidTransaction");
    EXPECT_EQ(count("t"), 0);
}

TEST_F(TransactionTest, AParseErrorAlsoAbortsAnExplicitTransaction) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("INSERT INTO t VALUES (1)", txn);
    fails("INSERT INTO", txn);
    EXPECT_EQ(count("t"), 0);
}

TEST_F(TransactionTest, AFailedAutocommitStatementChangesNothing) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    fails("INSERT INTO t VALUES (2), ('not a number')");
    fails("INSERT INTO t VALUES (3, 4)");
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1}));
}

TEST_F(TransactionTest, LocksAreReleasedByRollbackAndCommit) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t a = begin();
    ok("UPDATE t SET id = 2", a);
    ok("ROLLBACK", a);
    uint64_t b = begin();
    EXPECT_EQ(ok("UPDATE t SET id = 3", b).rows_affected, 1);
    ok("COMMIT", b);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{3}));
}

// ---- isolation ---------------------------------------------------------------

TEST_F(TransactionTest, UncommittedWritesAreInvisibleBecauseReadersWait) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t writer = begin();
    ok("UPDATE t SET id = 2", writer);

    auto error = fails("SELECT id FROM t"); // autocommit reader blocks on the X row lock
    EXPECT_EQ(error.code, "LockTimeout");

    ok("COMMIT", writer);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{2}));
}

TEST_F(TransactionTest, ABlockedReaderProceedsOnceTheWriterRollsBack) {
    reopen(10s);
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t writer = begin();
    ok("UPDATE t SET id = 2", writer);

    auto reader = std::async(std::launch::async, [&] { return ids("SELECT id FROM t"); });
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(reader.wait_for(0ms), std::future_status::timeout);
    ok("ROLLBACK", writer);
    EXPECT_EQ(reader.get(), (Ids{1}));
}

TEST_F(TransactionTest, ReadsAreRepeatable) {
    ok("CREATE TABLE t (id INT, v INT)");
    ok("INSERT INTO t VALUES (1, 10), (2, 20)");

    uint64_t reader = begin();
    EXPECT_EQ(ids("SELECT v FROM t WHERE id = 1", reader), (Ids{10}));

    // Another transaction may not change a row the reader has seen.
    EXPECT_EQ(fails("UPDATE t SET v = 11 WHERE id = 1").code, "LockTimeout");
    EXPECT_EQ(fails("DELETE FROM t WHERE id = 1").code, "LockTimeout");

    EXPECT_EQ(ids("SELECT v FROM t WHERE id = 1", reader), (Ids{10}));
    ok("COMMIT", reader);
    EXPECT_EQ(ok("UPDATE t SET v = 11 WHERE id = 1").rows_affected, 1);
}

TEST_F(TransactionTest, ConcurrentReadersShareRows) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1), (2)");
    uint64_t a = begin();
    uint64_t b = begin();
    EXPECT_EQ(ids("SELECT id FROM t", a), (Ids{1, 2}));
    EXPECT_EQ(ids("SELECT id FROM t", b), (Ids{1, 2}));
    ok("COMMIT", a);
    ok("COMMIT", b);
}

TEST_F(TransactionTest, PredicateReadsTakeNoRangeLocks) {
    ok("CREATE TABLE t (id INT, v INT)");
    ok("INSERT INTO t VALUES (1, 1)");
    uint64_t reader = begin();
    EXPECT_EQ(ids("SELECT id FROM t WHERE id > 5", reader), (Ids{}));
    // Only existing rows are locked: a row that would match the predicate can still be
    // inserted by someone else (a phantom is allowed).
    EXPECT_EQ(ok("INSERT INTO t VALUES (10, 10)").rows_affected, 1);
    ok("COMMIT", reader);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1, 10}));
}

TEST_F(TransactionTest, ScansWaitOnEveryRowTheyExamine) {
    ok("CREATE TABLE t (id INT, v INT)");
    ok("INSERT INTO t VALUES (1, 1), (2, 2)");
    uint64_t writer = begin();
    ok("UPDATE t SET v = 100 WHERE id = 1", writer);
    // There is no index, so even a query for row 2 has to read (and lock) row 1.
    EXPECT_EQ(fails("SELECT v FROM t WHERE id = 2").code, "LockTimeout");
    ok("COMMIT", writer);
    EXPECT_EQ(ids("SELECT v FROM t WHERE id = 2"), (Ids{2}));
}

TEST_F(TransactionTest, ATransactionSeesItsOwnWrites) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("INSERT INTO t VALUES (1), (2)", txn);
    ok("UPDATE t SET id = id + 10", txn);
    ok("DELETE FROM t WHERE id = 11", txn);
    EXPECT_EQ(ids("SELECT id FROM t", txn), (Ids{12}));
    ok("COMMIT", txn);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{12}));
}

TEST_F(TransactionTest, ReadThenWriteInOneTransactionUpgradesTheLock) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t txn = begin();
    EXPECT_EQ(count("t", txn), 1);
    EXPECT_EQ(ok("UPDATE t SET id = 5", txn).rows_affected, 1);
    ok("COMMIT", txn);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{5}));
}

TEST_F(TransactionTest, ADeletedRowStaysLockedUntilTheDeleterEnds) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1), (2)");
    uint64_t deleter = begin();
    ok("DELETE FROM t WHERE id = 1", deleter);
    // A reader must wait for the outcome instead of silently skipping the tombstone.
    EXPECT_EQ(fails("SELECT id FROM t").code, "LockTimeout");
    ok("ROLLBACK", deleter);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1, 2}));
}

TEST_F(TransactionTest, RowsInsertedByAnotherTransactionDoNotReuseLockedSlots) {
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1), (2)");
    uint64_t deleter = begin();
    ok("DELETE FROM t", deleter);
    // New rows must not land in the slots the deleter may still roll back into.
    ok("INSERT INTO t VALUES (3)");
    ok("ROLLBACK", deleter);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1, 2, 3}));
}

// ---- DDL ---------------------------------------------------------------------

TEST_F(TransactionTest, CreateTableRollsBack) {
    uint64_t txn = begin();
    ok("CREATE TABLE t (id INT)", txn);
    ok("INSERT INTO t VALUES (1)", txn);
    EXPECT_EQ(count("t", txn), 1);
    ok("ROLLBACK", txn);
    EXPECT_EQ(fails("SELECT * FROM t").stage, db::Stage::Bind);
    auto tables = db_->describeTables();
    ASSERT_TRUE(tables.isOk());
    EXPECT_TRUE(tables.value().empty());
    ok("CREATE TABLE t (name VARCHAR(5))"); // the name is free again, with a new shape
    ok("INSERT INTO t VALUES ('x')");
}

TEST_F(TransactionTest, CreateTableCommits) {
    uint64_t txn = begin();
    ok("CREATE TABLE t (id INT)", txn);
    ok("INSERT INTO t VALUES (7)", txn);
    ok("COMMIT", txn);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{7}));
    reopen();
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{7}));
}

TEST_F(TransactionTest, UncommittedCreateTableIsNotVisibleToOthers) {
    uint64_t txn = begin();
    ok("CREATE TABLE t (id INT)", txn);
    // The catalog is locked until the creator finishes, so others wait rather than see a half-made table.
    EXPECT_EQ(fails("SELECT * FROM t").code, "LockTimeout");
    EXPECT_EQ(fails("CREATE TABLE u (id INT)").code, "LockTimeout");
    ok("COMMIT", txn);
    ok("SELECT * FROM t");
}

TEST_F(TransactionTest, AFailedCreateInsideATransactionLeavesNothingBehind) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("CREATE TABLE u (id INT)", txn);
    fails("CREATE TABLE t (id INT)", txn); // duplicate: aborts the whole transaction
    EXPECT_EQ(fails("SELECT * FROM u").stage, db::Stage::Bind);
    auto tables = db_->describeTables();
    ASSERT_TRUE(tables.isOk());
    EXPECT_EQ(tables.value().size(), 1u);
}

TEST_F(TransactionTest, DescribeTablesInsideATransaction) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("CREATE TABLE u (id INT)", txn);
    auto inside = db_->describeTables(txn);
    ASSERT_TRUE(inside.isOk()) << inside.error().message;
    EXPECT_EQ(inside.value().size(), 2u);
    ok("ROLLBACK", txn);
    auto after = db_->describeTables();
    ASSERT_TRUE(after.isOk());
    EXPECT_EQ(after.value().size(), 1u);
}

// ---- undo spilling and cleanup -----------------------------------------------

TEST_F(TransactionTest, LargeTransactionsSpillUndoToDiskAndStillRollBack) {
    reopen(5s, 512);
    ok("CREATE TABLE t (id INT, pad VARCHAR(100))");
    ok("INSERT INTO t VALUES (0, 'seed')");

    uint64_t txn = begin();
    for (int i = 1; i <= 60; ++i)
        ok("INSERT INTO t VALUES (" + std::to_string(i) + ", '" + std::string(80, 'p') + "')", txn);
    ok("UPDATE t SET pad = 'changed' WHERE id = 0", txn);
    EXPECT_GE(spillFiles(), 1u);
    EXPECT_EQ(count("t", txn), 61);

    ok("ROLLBACK", txn);
    EXPECT_EQ(spillFiles(), 0u);
    auto rows = ok("SELECT id, pad FROM t").rows;
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(std::get<std::string>(rows[0].get(1)), "seed");
}

TEST_F(TransactionTest, SpillFilesAreRemovedOnCommit) {
    reopen(5s, 256);
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    for (int i = 0; i < 40; ++i) ok("INSERT INTO t VALUES (" + std::to_string(i) + ")", txn);
    EXPECT_GE(spillFiles(), 1u);
    ok("COMMIT", txn);
    EXPECT_EQ(spillFiles(), 0u);
    EXPECT_EQ(count("t"), 40);
}

TEST_F(TransactionTest, SpillFilesAreRemovedWhenAStatementFails) {
    reopen(5s, 256);
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    for (int i = 0; i < 40; ++i) ok("INSERT INTO t VALUES (" + std::to_string(i) + ")", txn);
    ASSERT_GE(spillFiles(), 1u);
    fails("SELECT nope FROM t", txn);
    EXPECT_EQ(spillFiles(), 0u);
    EXPECT_EQ(count("t"), 0);
}

// ---- durability across restart ------------------------------------------------

TEST_F(TransactionTest, CommittedDataSurvivesARestartAndUncommittedDataDoesNot) {
    ok("CREATE TABLE t (id INT)");
    uint64_t committed = begin();
    ok("INSERT INTO t VALUES (1)", committed);
    ok("COMMIT", committed);
    uint64_t pending = begin();
    ok("INSERT INTO t VALUES (2)", pending);
    ok("DELETE FROM t WHERE id = 1", pending);

    reopen(); // closing the database rolls back what is still open
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{1}));
}

TEST_F(TransactionTest, ShutdownRollsBackOpenTransactionsAndRefusesNewWork) {
    ok("CREATE TABLE t (id INT)");
    uint64_t txn = begin();
    ok("INSERT INTO t VALUES (1)", txn);
    db_->shutdownTransactions();
    EXPECT_EQ(fails("SELECT 1").code, "DatabaseClosed");
    EXPECT_EQ(fails("COMMIT", txn).code, "DatabaseClosed");
    reopen();
    EXPECT_EQ(count("t"), 0);
}

// ---- cancellation -------------------------------------------------------------

TEST_F(TransactionTest, RollbackInterruptsAStatementBlockedOnALock) {
    reopen(30s);
    ok("CREATE TABLE t (id INT)");
    ok("INSERT INTO t VALUES (1)");
    uint64_t holder = begin();
    ok("UPDATE t SET id = 2", holder);

    uint64_t waiter = begin();
    auto blocked    = std::async(std::launch::async, [&] { return db_->execute("SELECT id FROM t", waiter); });
    std::this_thread::sleep_for(150ms);
    ASSERT_EQ(blocked.wait_for(0ms), std::future_status::timeout);

    auto start = std::chrono::steady_clock::now();
    ok("ROLLBACK", waiter); // runs on another thread, while the statement waits
    auto outcome = blocked.get();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);
    EXPECT_TRUE(std::holds_alternative<db::QueryError>(outcome));
    EXPECT_EQ(fails("SELECT 1", waiter).code, "InvalidTransaction");

    ok("COMMIT", holder);
    EXPECT_EQ(ids("SELECT id FROM t"), (Ids{2}));
}

// ---- concurrency --------------------------------------------------------------

TEST_F(TransactionTest, ConcurrentAutocommitInsertsAreAllKept) {
    reopen(10s);
    ok("CREATE TABLE t (id INT)");
    constexpr int THREADS = 6, PER_THREAD = 25;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < PER_THREAD; ++i) {
                auto outcome = db_->execute("INSERT INTO t VALUES (" + std::to_string(t * 1000 + i) + ")");
                if (!db::isOk(outcome)) ++failures;
            }
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(count("t"), THREADS * PER_THREAD);
    auto all = ids("SELECT id FROM t");
    EXPECT_EQ(std::set<int32_t>(all.begin(), all.end()).size(), all.size());
}

TEST_F(TransactionTest, ConcurrentCountersNeverLoseAnUpdate) {
    reopen(200ms); // upgrade deadlocks are only broken by the timeout for now
    ok("CREATE TABLE t (id INT, v INT)");
    ok("INSERT INTO t VALUES (1, 0)");
    constexpr int THREADS = 4, PER_THREAD = 15;
    std::atomic<int> committed{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < PER_THREAD; ++i) {
                // Read-modify-write: a lock timeout is allowed (no deadlock detection yet),
                // a lost update is not.
                auto outcome = db_->execute("UPDATE t SET v = v + 1 WHERE id = 1");
                if (db::isOk(outcome)) ++committed;
            }
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_GT(committed.load(), 0);
    EXPECT_EQ(ids("SELECT v FROM t"), (Ids{committed.load()}));
}

TEST_F(TransactionTest, ConcurrentTransfersKeepTheTotalConstant) {
    reopen(200ms); // deadlocks are broken by the timeout until detection exists
    ok("CREATE TABLE acct (id INT, balance INT)");
    ok("INSERT INTO acct VALUES (1, 100), (2, 100), (3, 100)");
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 8; ++i) {
                const int from = 1 + (t + i) % 3, to = 1 + (t + i + 1) % 3;
                auto begun     = db_->execute("BEGIN");
                if (!db::isOk(begun)) continue;
                const uint64_t txn = std::get<db::QueryResult>(begun).transaction_id;
                auto a = db_->execute("UPDATE acct SET balance = balance - 5 WHERE id = " + std::to_string(from), txn);
                if (!db::isOk(a)) continue; // aborted by the failure
                auto b = db_->execute("UPDATE acct SET balance = balance + 5 WHERE id = " + std::to_string(to), txn);
                if (!db::isOk(b)) continue;
                (void)db_->execute(i % 2 ? "COMMIT" : "ROLLBACK", txn);
            }
        });
    }
    for (auto& th : threads) th.join();
    auto sum = ok("SELECT SUM(balance) FROM acct").rows.at(0).get(0);
    EXPECT_EQ(std::get<int64_t>(sum), 300);
}

TEST_F(TransactionTest, NoUndoFilesOrSessionsLeakAfterManyTransactions) {
    reopen(5s, 128);
    ok("CREATE TABLE t (id INT)");
    for (int i = 0; i < 20; ++i) {
        uint64_t txn = begin();
        for (int j = 0; j < 10; ++j) ok("INSERT INTO t VALUES (1)", txn);
        ok(i % 2 ? "COMMIT" : "ROLLBACK", txn);
    }
    EXPECT_EQ(count("t"), 100);
    EXPECT_EQ(spillFiles(), 0u);
}

} // namespace
