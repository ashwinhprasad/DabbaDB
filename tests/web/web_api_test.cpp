// tests/web/web_api_test.cpp
//
// The JSON API of dabbadb-web against a real `dabbadb serve` on a free loopback port,
// and the HTTP routes over a real socket.
#include <gtest/gtest.h>

#include "client/client.h"
#include "database/database.h"
#include "server/server.h"
#include "web/api.h"
#include "web/json_codec.h"
#include "web/routes.h"

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <filesystem>
#include <memory>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

class WebApiTest : public ::testing::Test {
protected:
    void SetUp() override {
        // One directory per process: ctest may run the cases in parallel.
        dir_ = fs::temp_directory_path() / ("dabbadb_web_api_test_" + std::to_string(::getpid()));
        fs::remove_all(dir_);

        db::Database::Options options;
        options.data_dir = dir_;
        auto opened      = db::Database::open(options);
        ASSERT_TRUE(opened.isOk()) << opened.error().message;
        db_ = opened.take();

        auto started = server::Server::start(*db_, "127.0.0.1", 0);
        ASSERT_TRUE(started.isOk()) << started.error().message;
        server_ = started.take();

        auto connected = client::Client::connect("127.0.0.1", server_->port());
        ASSERT_TRUE(connected.isOk()) << connected.error();
        client_ = connected.take();
        api_    = std::make_unique<web::Api>(*client_);
    }

    void TearDown() override {
        api_.reset();
        client_.reset();
        server_.reset();
        db_.reset();
        fs::remove_all(dir_);
    }

    // POST /api/execute with `sql`; the body is parsed so tests read fields, not text.
    json execute(const std::string& sql, int expected_status = 200) {
        web::Response response = api_->execute(json{{"sql", sql}}.dump());
        EXPECT_EQ(response.status, expected_status) << response.body;
        return json::parse(response.body);
    }

    fs::path                        dir_;
    std::unique_ptr<db::Database>   db_;
    std::unique_ptr<server::Server> server_;
    std::unique_ptr<client::Client> client_;
    std::unique_ptr<web::Api>       api_;
};

TEST_F(WebApiTest, HealthReportsTheServer) {
    json health = json::parse(api_->health().body);
    EXPECT_TRUE(health["connected"]);
    EXPECT_EQ(health["server_version"], server::VERSION);
    EXPECT_EQ(health["server"], "127.0.0.1:" + std::to_string(server_->port()));
}

TEST_F(WebApiTest, ExecuteReturnsRowsAsStrings) {
    execute("CREATE TABLE t (id INT, big BIGINT, name VARCHAR(10))");
    execute("INSERT INTO t VALUES (1, 9007199254740993, 'Ada')");
    json out = execute("SELECT * FROM t");

    ASSERT_EQ(out["outcomes"].size(), 1u);
    const json& result = out["outcomes"][0]["result"];
    EXPECT_EQ(result["command_tag"], "SELECT");
    EXPECT_EQ(result["columns"][1]["type"], "INT64");
    EXPECT_EQ(result["columns"][2]["type_text"], "VARCHAR(10)");
    EXPECT_TRUE(result["columns"][0]["numeric"]);
    EXPECT_FALSE(result["columns"][2]["numeric"]);
    EXPECT_EQ(result["total_rows"], 1);
    EXPECT_FALSE(result["truncated"]);
    // 2^53 + 1 survives only because it is text.
    EXPECT_EQ(result["rows"][0], (json::array({"1", "9007199254740993", "Ada"})));
}

TEST_F(WebApiTest, ScriptRunsInOrderAndStopsAtTheFirstError) {
    json out = execute("CREATE TABLE t (id INT); INSERT INTO t VALUES (1); SELECT * FROM nope; INSERT INTO t VALUES (2);");

    ASSERT_EQ(out["outcomes"].size(), 3u);
    EXPECT_EQ(out["outcomes"][0]["result"]["command_tag"], "CREATE TABLE");
    EXPECT_EQ(out["outcomes"][1]["result"]["rows_affected"], 1);
    EXPECT_EQ(out["outcomes"][2]["error"]["stage"], "bind");
    EXPECT_EQ(out["outcomes"][2]["sql"], "SELECT * FROM nope;");

    // The statement after the error was not run.
    json rows = execute("SELECT * FROM t");
    EXPECT_EQ(rows["outcomes"][0]["result"]["total_rows"], 1);
}

TEST_F(WebApiTest, AnUnterminatedLastStatementStillRuns) {
    json out = execute("CREATE TABLE t (id INT)");
    ASSERT_EQ(out["outcomes"].size(), 1u);
    EXPECT_EQ(out["outcomes"][0]["result"]["command_tag"], "CREATE TABLE");
}

TEST_F(WebApiTest, ParseErrorsCarryAPosition) {
    json out = execute("SELECT * FORM t;");
    ASSERT_EQ(out["outcomes"].size(), 1u);
    const json& error = out["outcomes"][0]["error"];
    EXPECT_EQ(error["stage"], "parse");
    EXPECT_EQ(error["line"], 1);
    EXPECT_GT(error["column"].get<int>(), 1);
    EXPECT_FALSE(error["message"].get<std::string>().empty());
}

TEST_F(WebApiTest, TransactionIdsAreDecimalStringsThatCarryAcrossRequests) {
    execute("CREATE TABLE t (id INT)");

    json begun = execute("BEGIN TRANSACTION");
    const std::string txn = begun["transaction_id"].get<std::string>();
    EXPECT_NE(txn, "0");
    EXPECT_EQ(begun["outcomes"][0]["result"]["transaction_state"], "active");
    EXPECT_EQ(begun["outcomes"][0]["result"]["transaction_id"], txn);

    auto with_txn = [&](const std::string& sql) {
        auto response = api_->execute(json{{"sql", sql}, {"transaction_id", txn}}.dump());
        EXPECT_EQ(response.status, 200) << response.body;
        return json::parse(response.body);
    };
    json inserted = with_txn("INSERT INTO t VALUES (1)");
    EXPECT_EQ(inserted["transaction_id"], txn); // still open

    json rolled = with_txn("ROLLBACK");
    EXPECT_EQ(rolled["transaction_id"], "0");
    EXPECT_EQ(rolled["outcomes"][0]["result"]["transaction_state"], "aborted");
    EXPECT_EQ(execute("SELECT * FROM t")["outcomes"][0]["result"]["total_rows"], 0);
}

TEST_F(WebApiTest, AutocommitRequestsReportNoOpenTransaction) {
    json out = execute("CREATE TABLE t (id INT)");
    EXPECT_EQ(out["transaction_id"], "0");
    EXPECT_EQ(out["outcomes"][0]["result"]["transaction_state"], "committed");
}

TEST_F(WebApiTest, ABeginInsideAScriptStaysOpenForTheNextRequest) {
    execute("CREATE TABLE t (id INT)");
    json out = execute("BEGIN; INSERT INTO t VALUES (1); INSERT INTO t VALUES (2);");
    const std::string txn = out["transaction_id"].get<std::string>();
    EXPECT_NE(txn, "0");
    json done = json::parse(api_->execute(json{{"sql", "COMMIT"}, {"transaction_id", txn}}.dump()).body);
    EXPECT_EQ(done["transaction_id"], "0");
    EXPECT_EQ(execute("SELECT * FROM t")["outcomes"][0]["result"]["total_rows"], 2);
}

TEST_F(WebApiTest, AFailureInsideATransactionClosesItAndReportsZero) {
    execute("CREATE TABLE t (id INT)");
    json out = execute("BEGIN; INSERT INTO t VALUES (1); SELECT * FROM nope; INSERT INTO t VALUES (2);");
    ASSERT_EQ(out["outcomes"].size(), 3u);
    EXPECT_EQ(out["outcomes"][2]["error"]["transaction_state"], "aborted");
    EXPECT_EQ(out["transaction_id"], "0");
    EXPECT_EQ(execute("SELECT * FROM t")["outcomes"][0]["result"]["total_rows"], 0);
}

TEST_F(WebApiTest, BadTransactionIdsInTheRequestAreRejected) {
    EXPECT_EQ(api_->execute(R"({"sql": "SELECT 1", "transaction_id": 5})").status, 400);      // must be a string
    EXPECT_EQ(api_->execute(R"({"sql": "SELECT 1", "transaction_id": "abc"})").status, 400);
    EXPECT_EQ(api_->execute(R"({"sql": "SELECT 1", "transaction_id": "5x"})").status, 400);
    EXPECT_EQ(api_->catalog("abc").status, 400);
    // A well-formed id that names nothing is a statement error, not a bad request.
    json out = json::parse(api_->execute(R"({"sql": "SELECT 1", "transaction_id": "99999999"})").body);
    EXPECT_EQ(out["outcomes"][0]["error"]["code"], "InvalidTransaction");
}

TEST_F(WebApiTest, LargeTransactionIdsKeepAllTheirDigits) {
    json out = json::parse(api_->execute(R"({"sql": "SELECT 1", "transaction_id": "18446744073709551615"})").body);
    EXPECT_EQ(out["outcomes"][0]["error"]["transaction_id"], "18446744073709551615");
}

TEST_F(WebApiTest, CatalogInsideATransactionSeesItsUncommittedCreateTable) {
    const std::string txn = execute("BEGIN")["transaction_id"].get<std::string>();
    api_->execute(json{{"sql", "CREATE TABLE inside (id INT)"}, {"transaction_id", txn}}.dump());
    json inside = json::parse(api_->catalog(txn).body);
    ASSERT_EQ(inside["tables"].size(), 1u);
    EXPECT_EQ(inside["tables"][0]["name"], "inside");
    api_->execute(json{{"sql", "ROLLBACK"}, {"transaction_id", txn}}.dump());
    EXPECT_EQ(json::parse(api_->catalog().body)["tables"].size(), 0u);
}

TEST_F(WebApiTest, MalformedRequestsAreRejected) {
    EXPECT_EQ(api_->execute("not json").status, 400);
    EXPECT_EQ(api_->execute("[]").status, 400);
    EXPECT_EQ(api_->execute("{}").status, 400);
    EXPECT_EQ(api_->execute(R"({"sql": 5})").status, 400);
    EXPECT_EQ(api_->execute(R"({"sql": "  ;; -- nothing\n"})").status, 400);

    json error = json::parse(api_->execute("{}").body);
    EXPECT_EQ(error["error"]["stage"], "request");
}

TEST_F(WebApiTest, CatalogListsTablesAndTheSystemTables) {
    execute("CREATE TABLE people (id INT, name VARCHAR(20))");
    json catalog = json::parse(api_->catalog().body);

    ASSERT_EQ(catalog["tables"].size(), 1u);
    const json& people = catalog["tables"][0];
    EXPECT_EQ(people["name"], "people");
    EXPECT_FALSE(people["file_name"].get<std::string>().empty());
    EXPECT_TRUE(people["table_id"].is_number_integer());
    ASSERT_EQ(people["columns"].size(), 2u);
    EXPECT_EQ(people["columns"][0]["ordinal"], 0);
    EXPECT_EQ(people["columns"][1]["ordinal"], 1);
    EXPECT_EQ(people["columns"][1]["type_text"], "VARCHAR(20)");

    ASSERT_EQ(catalog["system_tables"].size(), 2u);
    EXPECT_EQ(catalog["system_tables"][0]["name"], "dabbadb_tables");
    EXPECT_EQ(catalog["system_tables"][0]["table_id"], 0);
    EXPECT_EQ(catalog["system_tables"][0]["file_name"], "system");
    EXPECT_EQ(catalog["system_tables"][1]["name"], "dabbadb_columns");
    EXPECT_EQ(catalog["system_tables"][1]["table_id"], 2);
    EXPECT_EQ(catalog["system_tables"][1]["columns"].size(), 5u);
}

TEST(WebJsonCodecTest, TextThatIsNotUtf8DoesNotThrow) {
    // A CHAR column holds whatever bytes were stored; 0xFF can never be valid UTF-8.
    json value{{"cell", std::string("a\xff")}};
    EXPECT_THROW(value.dump(), json::type_error); // the plain dump would take the response down
    EXPECT_NO_THROW(json::parse(web::dump(value)));
}

TEST_F(WebApiTest, ALostServerIsABadGatewayNotAStatementError) {
    execute("CREATE TABLE t (id INT)");
    server_->shutdown();

    json health = json::parse(api_->health().body);
    EXPECT_FALSE(health["connected"]);

    json out = execute("SELECT * FROM t", 502);
    EXPECT_EQ(out["error"]["stage"], "transport");
    EXPECT_EQ(api_->catalog().status, 502);
}

TEST_F(WebApiTest, RoutesServeTheApiAndTheUi) {
    httplib::Server http;
    web::installRoutes(http, *api_);
    const int port = http.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread serving([&] { http.listen_after_bind(); });
    http.wait_until_ready();

    {
        httplib::Client http_client("127.0.0.1", port);

        auto index = http_client.Get("/");
        ASSERT_TRUE(index);
        EXPECT_EQ(index->status, 200);
        EXPECT_NE(index->get_header_value("Content-Type").find("text/html"), std::string::npos);
        EXPECT_NE(index->body.find("DabbaDB"), std::string::npos);

        auto script = http_client.Get("/app.js");
        ASSERT_TRUE(script);
        EXPECT_EQ(script->status, 200);
        EXPECT_NE(script->get_header_value("Content-Type").find("javascript"), std::string::npos);
        EXPECT_NE(script->body.find("renderCatalog"), std::string::npos);

        auto completer = http_client.Get("/complete.js");
        ASSERT_TRUE(completer);
        EXPECT_EQ(completer->status, 200);
        EXPECT_NE(completer->body.find("attachAutocomplete"), std::string::npos);

        auto css = http_client.Get("/app.css");
        ASSERT_TRUE(css);
        EXPECT_EQ(css->status, 200);

        auto health = http_client.Get("/api/health");
        ASSERT_TRUE(health);
        EXPECT_TRUE(json::parse(health->body)["connected"]);

        auto executed = http_client.Post("/api/execute", R"({"sql": "CREATE TABLE r (id INT);"})", "application/json");
        ASSERT_TRUE(executed);
        EXPECT_EQ(executed->status, 200);
        EXPECT_EQ(json::parse(executed->body)["outcomes"][0]["result"]["command_tag"], "CREATE TABLE");

        auto catalog = http_client.Get("/api/catalog");
        ASSERT_TRUE(catalog);
        EXPECT_EQ(json::parse(catalog->body)["tables"][0]["name"], "r");

        auto missing_page = http_client.Get("/nope");
        ASSERT_TRUE(missing_page);
        EXPECT_EQ(missing_page->status, 404);

        auto missing_api = http_client.Get("/api/nope");
        ASSERT_TRUE(missing_api);
        EXPECT_EQ(missing_api->status, 404);
        EXPECT_EQ(json::parse(missing_api->body)["error"]["code"], "NotFound");
    }

    http.stop();
    serving.join();
}

} // namespace
