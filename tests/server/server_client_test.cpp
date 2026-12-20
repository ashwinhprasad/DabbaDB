// tests/server/server_client_test.cpp
//
// A real gRPC server on a free loopback port, a real client, and the REPL driven by a
// scripted input: everything but the terminal.
#include <gtest/gtest.h>

#include "client/client.h"
#include "client/repl.h"
#include "database/database.h"
#include "server/server.h"

#include <deque>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace {

class ScriptedSource final : public client::LineSource {
public:
    explicit ScriptedSource(std::deque<std::string> lines) : lines_(std::move(lines)) {}

    Read read(const std::string&) override {
        Read result;
        if (lines_.empty()) {
            return result;
        }
        result.kind = Read::Kind::Line;
        result.text = lines_.front();
        lines_.pop_front();
        return result;
    }
    void remember(const std::string& statement) override { remembered.push_back(statement); }
    bool interactive() const override { return false; }

    std::vector<std::string> remembered;

private:
    std::deque<std::string> lines_;
};

class ServerClientTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / "dabbadb_server_client_test";
        fs::remove_all(dir_);

        db::Database::Options options;
        options.data_dir = dir_;
        auto opened      = db::Database::open(options);
        ASSERT_TRUE(opened.isOk()) << opened.error().message;
        db_ = opened.take();

        auto started = server::Server::start(*db_, "127.0.0.1", 0);
        ASSERT_TRUE(started.isOk()) << started.error().message;
        server_ = started.take();
        ASSERT_GT(server_->port(), 0);

        auto connected = client::Client::connect("127.0.0.1", server_->port());
        ASSERT_TRUE(connected.isOk()) << connected.error();
        client_ = connected.take();
    }

    void TearDown() override {
        client_.reset();
        server_.reset();
        db_.reset();
        fs::remove_all(dir_);
    }

    client::ResultSet ok(const std::string& sql) {
        auto reply = client_->execute(sql);
        EXPECT_TRUE(reply.isOk()) << reply.error();
        if (!reply.isOk()) return {};
        auto outcome = reply.take();
        const auto* result = std::get_if<client::ResultSet>(&outcome);
        EXPECT_NE(result, nullptr) << sql;
        return result ? *result : client::ResultSet{};
    }

    client::StatementError fails(const std::string& sql) {
        auto reply = client_->execute(sql);
        EXPECT_TRUE(reply.isOk()) << reply.error();
        if (!reply.isOk()) return {};
        auto outcome = reply.take();
        const auto* error = std::get_if<client::StatementError>(&outcome);
        EXPECT_NE(error, nullptr) << sql << " unexpectedly succeeded";
        return error ? *error : client::StatementError{};
    }

    fs::path                        dir_;
    std::unique_ptr<db::Database>   db_;
    std::unique_ptr<server::Server> server_;
    std::unique_ptr<client::Client> client_;
};

TEST_F(ServerClientTest, ConnectReportsTheServerVersion) {
    EXPECT_EQ(client_->serverVersion(), server::VERSION);
    EXPECT_EQ(client_->target(), "127.0.0.1:" + std::to_string(server_->port()));
}

TEST_F(ServerClientTest, EveryColumnTypeRoundTrips) {
    ok("CREATE TABLE t (a INT, b BIGINT, c DOUBLE, d BOOL, e CHAR(3), f VARCHAR(10))");
    ok("INSERT INTO t VALUES (-7, 9000000000, 2.5, TRUE, 'ab', 'héllo')");

    auto result = ok("SELECT * FROM t");
    ASSERT_EQ(result.columns.size(), 6u);
    EXPECT_EQ(result.columns[0].type, "INT32");
    EXPECT_EQ(result.columns[4].typeText(), "CHAR(3)");
    EXPECT_EQ(result.columns[5].typeText(), "VARCHAR(10)");
    EXPECT_TRUE(result.columns[2].numeric);
    EXPECT_FALSE(result.columns[3].numeric);

    ASSERT_EQ(result.rows.size(), 1u);
    const auto& row = result.rows[0];
    EXPECT_EQ(row[0], "-7");
    EXPECT_EQ(row[1], "9000000000");
    EXPECT_EQ(row[2], "2.5");
    EXPECT_EQ(row[3], "true");
    EXPECT_EQ(row[5], "héllo");
}

TEST_F(ServerClientTest, WholeDoubleStillLooksLikeADouble) {
    ok("CREATE TABLE t (c DOUBLE)");
    ok("INSERT INTO t VALUES (2.0)");
    EXPECT_EQ(ok("SELECT c FROM t").rows[0][0], "2.0");
}

TEST_F(ServerClientTest, DmlReportsAffectedRows) {
    ok("CREATE TABLE t (id INT)");
    auto inserted = ok("INSERT INTO t VALUES (1), (2), (3)");
    EXPECT_EQ(inserted.command_tag, "INSERT");
    EXPECT_EQ(inserted.rows_affected, 3);
    EXPECT_EQ(ok("DELETE FROM t WHERE id > 1").rows_affected, 2);
}

TEST_F(ServerClientTest, StatementErrorsComeBackAsDataNotTransportFailures) {
    auto parse = fails("SELEC 1");
    EXPECT_EQ(parse.stage, "parse");
    EXPECT_TRUE(parse.has_position);
    EXPECT_EQ(parse.line, 1u);

    auto bind = fails("SELECT * FROM nowhere");
    EXPECT_EQ(bind.stage, "bind");
    EXPECT_EQ(bind.code, "TableNotFound");
    EXPECT_TRUE(bind.has_position);
}

TEST_F(ServerClientTest, ListTables) {
    ok("CREATE TABLE a (x INT)");
    ok("CREATE TABLE b (y VARCHAR(4))");

    auto tables = client_->listTables();
    ASSERT_TRUE(tables.isOk()) << tables.error();
    ASSERT_EQ(tables.value().size(), 2u);
    EXPECT_EQ(tables.value()[0].name, "a");
    EXPECT_EQ(tables.value()[1].columns[0].typeText(), "VARCHAR(4)");
}

TEST_F(ServerClientTest, CatalogListingHasLocationsAndTheSystemTables) {
    ok("CREATE TABLE a (x INT)");

    auto listing = client_->describeCatalog();
    ASSERT_TRUE(listing.isOk()) << listing.error();

    ASSERT_EQ(listing.value().tables.size(), 1u);
    const auto& a = listing.value().tables[0];
    EXPECT_EQ(a.name, "a");
    EXPECT_FALSE(a.file_name.empty());
    EXPECT_GT(a.table_id, 3); // 0..3 belong to the catalog's own two tables

    // The catalog's own tables are reported apart, never among the registered ones.
    ASSERT_EQ(listing.value().system_tables.size(), 2u);
    EXPECT_EQ(listing.value().system_tables[0].name, "dabbadb_tables");
    EXPECT_EQ(listing.value().system_tables[0].table_id, 0);
    EXPECT_EQ(listing.value().system_tables[0].file_name, "system");
    EXPECT_EQ(listing.value().system_tables[0].columns.size(), 3u);
    EXPECT_EQ(listing.value().system_tables[1].name, "dabbadb_columns");
    EXPECT_EQ(listing.value().system_tables[1].table_id, 2);
    EXPECT_EQ(listing.value().system_tables[1].columns.size(), 5u);
}

TEST_F(ServerClientTest, PingAnswersWithTheVersion) {
    auto pong = client_->ping();
    ASSERT_TRUE(pong.isOk()) << pong.error();
    EXPECT_EQ(pong.value(), server::VERSION);
}

TEST_F(ServerClientTest, ManyRowsSurviveTheTrip) {
    ok("CREATE TABLE t (id INT, s VARCHAR(40))");
    std::string insert = "INSERT INTO t VALUES ";
    for (int i = 0; i < 300; ++i) {
        insert += std::string(i ? "," : "") + "(" + std::to_string(i) + ", 'row number " +
                  std::to_string(i) + "')";
    }
    ok(insert);
    auto result = ok("SELECT * FROM t");
    EXPECT_EQ(result.rows.size(), 300u);
    EXPECT_EQ(result.rows[299][1], "row number 299");
}

TEST_F(ServerClientTest, TwoClientsShareOneDatabase) {
    ok("CREATE TABLE t (id INT)");
    auto second = client::Client::connect("127.0.0.1", server_->port());
    ASSERT_TRUE(second.isOk()) << second.error();
    auto other = second.take();

    ASSERT_TRUE(other->execute("INSERT INTO t VALUES (42)").isOk());
    EXPECT_EQ(ok("SELECT id FROM t").rows[0][0], "42");
}

TEST_F(ServerClientTest, ExplicitTransactionsCarryTheirIdOverTheWire) {
    ok("CREATE TABLE t (id INT)");
    auto begun = ok("BEGIN TRANSACTION");
    ASSERT_NE(begun.transaction_id, 0u);
    EXPECT_EQ(begun.transaction_state, "active");
    const uint64_t txn = begun.transaction_id;

    auto inserted = client_->execute("INSERT INTO t VALUES (1)", txn);
    ASSERT_TRUE(inserted.isOk()) << inserted.error();
    EXPECT_EQ(std::get<client::ResultSet>(inserted.value()).transaction_id, txn);

    // A second client, with no transaction, is blocked by the uncommitted row.
    auto second = client::Client::connect("127.0.0.1", server_->port());
    ASSERT_TRUE(second.isOk()) << second.error();
    auto other = second.take();

    auto committed = client_->execute("END TRANSACTION", txn);
    ASSERT_TRUE(committed.isOk()) << committed.error();
    EXPECT_EQ(std::get<client::ResultSet>(committed.value()).transaction_state, "committed");

    auto seen = other->execute("SELECT id FROM t");
    ASSERT_TRUE(seen.isOk());
    EXPECT_EQ(std::get<client::ResultSet>(seen.value()).rows.size(), 1u);
}

TEST_F(ServerClientTest, AnyClientCanUseATransactionIdAndRollbackWorks) {
    ok("CREATE TABLE t (id INT)");
    const uint64_t txn = ok("BEGIN").transaction_id;
    ASSERT_TRUE(client_->execute("INSERT INTO t VALUES (1)", txn).isOk());

    auto second = client::Client::connect("127.0.0.1", server_->port());
    ASSERT_TRUE(second.isOk());
    auto rolled = second.value()->execute("ROLLBACK", txn); // the id, not the connection, names the session
    ASSERT_TRUE(rolled.isOk()) << rolled.error();
    EXPECT_EQ(std::get<client::ResultSet>(rolled.value()).transaction_state, "aborted");
    EXPECT_TRUE(ok("SELECT * FROM t").rows.empty());
}

TEST_F(ServerClientTest, UnknownTransactionIdsAndFailuresComeBackAsStatementErrors) {
    auto unknown = client_->execute("SELECT 1", 424242);
    ASSERT_TRUE(unknown.isOk()) << unknown.error();
    const auto* error = std::get_if<client::StatementError>(&unknown.value());
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->code, "InvalidTransaction");

    ok("CREATE TABLE t (id INT)");
    const uint64_t txn = ok("BEGIN").transaction_id;
    auto failed = client_->execute("SELECT * FROM missing", txn);
    ASSERT_TRUE(failed.isOk());
    const auto* failure = std::get_if<client::StatementError>(&failed.value());
    ASSERT_NE(failure, nullptr);
    EXPECT_EQ(failure->transaction_id, txn);
    EXPECT_EQ(failure->transaction_state, "aborted");
}

TEST_F(ServerClientTest, ListTablesInsideATransactionSeesItsCreateTable) {
    const uint64_t txn = ok("BEGIN").transaction_id;
    ASSERT_TRUE(client_->execute("CREATE TABLE t (id INT)", txn).isOk());
    auto inside = client_->listTables(txn);
    ASSERT_TRUE(inside.isOk()) << inside.error();
    EXPECT_EQ(inside.value().size(), 1u);
    ASSERT_TRUE(client_->execute("ROLLBACK", txn).isOk());
    auto after = client_->listTables();
    ASSERT_TRUE(after.isOk());
    EXPECT_TRUE(after.value().empty());
}

TEST_F(ServerClientTest, AfterShutdownCallsFailAsTransportErrors) {
    server_->shutdown();
    server_->wait();
    auto reply = client_->execute("SELECT 1");
    EXPECT_FALSE(reply.isOk());
    EXPECT_FALSE(reply.error().empty());
}

TEST(ClientConnect, NothingListeningIsAClearError) {
    // Port 1 is privileged and unused.
    auto connected = client::Client::connect("127.0.0.1", 1, std::chrono::milliseconds(300));
    ASSERT_FALSE(connected.isOk());
    EXPECT_NE(connected.error().find("127.0.0.1:1"), std::string::npos);
}

TEST(ServerStart, PortInUseIsAnError) {
    auto dir = fs::temp_directory_path() / "dabbadb_server_port_test";
    fs::remove_all(dir);
    db::Database::Options options;
    options.data_dir = dir;
    auto opened      = db::Database::open(options);
    ASSERT_TRUE(opened.isOk());
    auto db = opened.take();

    auto started = server::Server::start(*db, "127.0.0.1", 0);
    ASSERT_TRUE(started.isOk());
    std::unique_ptr<server::Server> first = started.take();
    auto second = server::Server::start(*db, "127.0.0.1", first->port());
    EXPECT_TRUE(second.isErr());

    first.reset(); // stop it before the db goes
    db.reset();
    fs::remove_all(dir);
}

class ReplTest : public ServerClientTest {
protected:
    struct Run {
        int         status;
        std::string out;
        std::string err;
        std::vector<std::string> remembered;
    };

    Run run(std::deque<std::string> lines) {
        ScriptedSource    source(std::move(lines));
        std::ostringstream out, err;
        client::Repl       repl(*client_, source, out, err);
        int status = repl.run();
        return {status, out.str(), err.str(), source.remembered};
    }
};

TEST_F(ReplTest, RunsStatementsAcrossLines) {
    auto result = run({"CREATE TABLE t (id INT);", "INSERT INTO t", "  VALUES (1), (2);",
                       "SELECT * FROM t;"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("INSERT 2"), std::string::npos) << result.out;
    EXPECT_NE(result.out.find("(2 rows)"), std::string::npos) << result.out;
    EXPECT_EQ(result.remembered.size(), 3u);
}

TEST_F(ReplTest, SeveralStatementsOnOneLine) {
    auto result = run({"CREATE TABLE t (id INT); INSERT INTO t VALUES (5); SELECT * FROM t;"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("(1 row)"), std::string::npos);
}

TEST_F(ReplTest, ScriptStopsAtTheFirstFailureWithStatusOne) {
    auto result = run({"SELECT * FROM missing;", "CREATE TABLE after (id INT);"});
    EXPECT_EQ(result.status, 1);
    EXPECT_NE(result.err.find("TableNotFound"), std::string::npos) << result.err;
    EXPECT_NE(result.err.find("LINE 1: SELECT * FROM missing;"), std::string::npos) << result.err;

    auto tables = client_->listTables();
    ASSERT_TRUE(tables.isOk());
    EXPECT_TRUE(tables.value().empty());
}

TEST_F(ReplTest, TransactionSpansStatementsAndCommits) {
    auto result = run({"CREATE TABLE t (id INT);", "BEGIN TRANSACTION;", "INSERT INTO t VALUES (1);",
                       "INSERT INTO t VALUES (2);", "END TRANSACTION;", "SELECT * FROM t;"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("(2 rows)"), std::string::npos) << result.out;
}

TEST_F(ReplTest, RollbackDiscardsTheTransaction) {
    auto result = run({"CREATE TABLE t (id INT);", "BEGIN;", "INSERT INTO t VALUES (1);", "ROLLBACK;",
                       "SELECT * FROM t;"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("(0 rows)"), std::string::npos) << result.out;
}

TEST_F(ReplTest, ALeftOpenTransactionIsRolledBackWhenTheReplEnds) {
    ok("CREATE TABLE t (id INT)");
    auto result = run({"BEGIN;", "INSERT INTO t VALUES (1);"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_TRUE(ok("SELECT * FROM t").rows.empty()); // would block or show the row otherwise
}

TEST_F(ReplTest, AFailedStatementEndsTheTransactionAndLaterStatementsAutocommit) {
    ok("CREATE TABLE t (id INT)");
    auto result = run({"BEGIN;", "INSERT INTO t VALUES (1);", "SELECT * FROM nope;"});
    EXPECT_EQ(result.status, 1);
    EXPECT_TRUE(ok("SELECT * FROM t").rows.empty());
}

TEST_F(ReplTest, LastStatementMayOmitTheSemicolon) {
    auto result = run({"CREATE TABLE t (id INT);", "SELECT * FROM t"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("(0 rows)"), std::string::npos);
}

TEST_F(ReplTest, BackslashCommands) {
    ok("CREATE TABLE people (id INT, name VARCHAR(8))");
    auto result = run({"\\dt", "\\d people", "\\?"});
    EXPECT_EQ(result.status, 0) << result.err;
    EXPECT_NE(result.out.find("people (id INT32, name VARCHAR(8))"), std::string::npos) << result.out;
    EXPECT_NE(result.out.find("Table \"people\""), std::string::npos);
    EXPECT_NE(result.out.find("quit"), std::string::npos);
}

TEST_F(ReplTest, QuitStopsReading) {
    auto result = run({"\\q", "CREATE TABLE t (id INT);"});
    EXPECT_EQ(result.status, 0);
    auto tables = client_->listTables();
    ASSERT_TRUE(tables.isOk());
    EXPECT_TRUE(tables.value().empty());
}

TEST_F(ReplTest, UnknownCommandAndMissingTableAreErrors) {
    EXPECT_EQ(run({"\\nope"}).status, 1);
    EXPECT_EQ(run({"\\d ghost"}).status, 1);
}

TEST_F(ReplTest, RunScriptRunsAllStatements) {
    ScriptedSource    source({});
    std::ostringstream out, err;
    client::Repl       repl(*client_, source, out, err);
    EXPECT_EQ(repl.runScript("CREATE TABLE t (id INT); INSERT INTO t VALUES (1); SELECT * FROM t"), 0)
        << err.str();
    EXPECT_NE(out.str().find("(1 row)"), std::string::npos);
    EXPECT_EQ(repl.runScript("SELECT * FROM nope;"), 1);
}

} // namespace
