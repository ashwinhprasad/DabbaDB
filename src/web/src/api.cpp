// src/web/src/api.cpp
#include "web/api.h"

#include "client/statement_splitter.h"
#include "web/json_codec.h"

#include <variant>
#include <vector>

namespace web {

using nlohmann::json;

namespace {

Response reply(int status, const json& body) {
    Response response;
    response.status = status;
    response.body   = dump(body);
    return response;
}

Response failure(int status, const std::string& stage, const std::string& code,
                 const std::string& message) {
    return reply(status, json{{"error", errorJson(stage, code, message)}});
}

std::string trim(const std::string& text) {
    constexpr const char* SPACE = " \t\r\n\f\v";
    const auto            first = text.find_first_not_of(SPACE);
    if (first == std::string::npos) {
        return "";
    }
    return text.substr(first, text.find_last_not_of(SPACE) - first + 1);
}

} // namespace

Response Api::health() {
    json out{{"server", client_.target()}};
    auto pong = client_.ping();
    if (pong.isOk()) {
        out["connected"]      = true;
        out["server_version"] = pong.value();
    } else {
        out["connected"] = false;
        out["error"]     = pong.error();
    }
    return reply(200, out);
}

Response Api::execute(const std::string& request_body) {
    json request = json::parse(request_body, nullptr, /*allow_exceptions=*/false);
    if (!request.is_object() || !request.contains("sql") || !request["sql"].is_string()) {
        return failure(400, "request", "BadRequest", "Expected a JSON object like {\"sql\": \"...\"}");
    }

    // The server runs one statement per call, so cut the text up here, the way the REPL
    // does for `-c`: an unterminated last statement still runs.
    client::SplitResult split = client::splitStatements(request["sql"].get<std::string>());
    std::vector<std::string> statements = std::move(split.statements);
    if (split.pending) {
        statements.push_back(trim(split.remainder));
    }
    if (statements.empty()) {
        return failure(400, "request", "EmptyStatement", "There is no SQL to run");
    }

    json outcomes = json::array();
    for (const std::string& statement : statements) {
        auto answer = client_.execute(statement);
        if (!answer.isOk()) {
            // Keep what already ran: those statements did take effect.
            json out{{"outcomes", std::move(outcomes)},
                     {"error", errorJson("transport", "Unavailable", answer.error())}};
            return reply(502, out);
        }
        client::ExecuteOutcome outcome = answer.take();
        if (const auto* result = std::get_if<client::ResultSet>(&outcome)) {
            outcomes.push_back(json{{"sql", statement}, {"result", toJson(*result)}});
        } else {
            outcomes.push_back(
                json{{"sql", statement}, {"error", toJson(std::get<client::StatementError>(outcome))}});
            break; // later statements are not run, as with `connect -c`
        }
    }
    return reply(200, json{{"outcomes", std::move(outcomes)}});
}

Response Api::catalog() {
    auto listing = client_.describeCatalog();
    if (!listing.isOk()) {
        return failure(502, "transport", "Unavailable", listing.error());
    }
    json tables        = json::array();
    json system_tables = json::array();
    for (const auto& table : listing.value().tables) {
        tables.push_back(toJson(table));
    }
    for (const auto& table : listing.value().system_tables) {
        system_tables.push_back(toJson(table));
    }
    return reply(200, json{{"tables", std::move(tables)}, {"system_tables", std::move(system_tables)}});
}

} // namespace web
