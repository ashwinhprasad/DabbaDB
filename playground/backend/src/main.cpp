// playground/backend/src/main.cpp
#include "db_session.h"
#include "execution/execution_engine.h"
#include "json_codec.h"
#include "plan_builder.h"

#include <httplib.h>

#include <chrono>
#include <cstdlib>
#include <iostream>

using namespace playground;

namespace {

// A response with more rows than this is cut off; the UI shows a truncation notice.
constexpr std::size_t MAX_RESPONSE_ROWS = 5000;

void sendJson(httplib::Response& res, const json& body, int status = 200) {
    res.status = status;
    res.set_content(body.dump(), "application/json");
}

void sendError(httplib::Response& res, int status, const PlanError& error) {
    sendJson(res, {{"ok", false}, {"error", errorToJson(error)}}, status);
}

json planReport(const BuildResult& built) {
    json schemas = json::object();
    for (const auto& [id, schema] : built.schemas) { schemas[id] = schema; }
    json errors = json::object();
    for (const auto& [id, error] : built.node_errors) { errors[id] = error; }
    return {{"schemas", schemas}, {"nodeErrors", errors}, {"planErrors", built.plan_errors}};
}

json tableToJson(catalog::SystemCatalog& catalog, const std::string& name) {
    auto info = unwrap(catalog.getTableInfo(name), {});
    json columns = json::array();
    for (const auto& column : info.columns) {
        columns.push_back({{"name", column.name},
                           {"type", columnTypeName(column.type)},
                           {"length", column.length}});
    }
    return {{"name", info.table_name}, {"columns", columns}};
}

int envInt(const char* name, int fallback) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::atoi(value) : fallback;
}

} // namespace

int main() {
    const char* data_dir_env = std::getenv("PLAYGROUND_DATA_DIR");
    DbSession   session(data_dir_env != nullptr ? data_dir_env : "./playground-data");

    if (auto opened = session.open(); opened.isErr()) {
        // Stay up so the UI can show the problem and offer a reset.
        std::cerr << "Database failed to open: " << opened.error().message << "\n";
    }

    httplib::Server server;

    server.set_exception_handler([](const httplib::Request&, httplib::Response& res,
                                    std::exception_ptr ep) {
        try {
            std::rethrow_exception(ep);
        } catch (const PlanError& error) {
            sendError(res, 400, error);
        } catch (const json::exception& error) {
            sendError(res, 400, PlanError("PlanInvalid", std::string("Bad JSON: ") + error.what()));
        } catch (const std::exception& error) {
            sendError(res, 500, PlanError("Internal", error.what()));
        }
    });

    // Every handler that touches the database takes the session lock for the whole
    // request, and refuses to run if the database never opened.
    auto guarded = [&](auto handler) {
        return [&session, handler](const httplib::Request& req, httplib::Response& res) {
            std::lock_guard<std::mutex> lock(session.mutex());
            if (!session.ready()) {
                sendError(res, 503,
                          PlanError("DatabaseUnavailable",
                                    "The database is not open: " + session.startupError()
                                        + ". Reset it from the toolbar."));
                return;
            }
            handler(req, res);
        };
    };

    server.Get("/api/health", [&](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(session.mutex());
        sendJson(res, {{"ok", true}, {"dbReady", session.ready()},
                       {"error", session.startupError()}});
    });

    server.Get("/api/catalog/tables", guarded([&](const httplib::Request&, httplib::Response& res) {
        auto names = unwrap(session.catalog().listTables(), {});
        json tables = json::array();
        for (const auto& name : names) {
            tables.push_back(tableToJson(session.catalog(), name));
        }
        sendJson(res, {{"ok", true}, {"tables", tables}});
    }));

    server.Post("/api/executor/validate", guarded([&](const httplib::Request& req, httplib::Response& res) {
        BuildResult built = buildPlan(json::parse(req.body), session.catalog());
        json        out   = planReport(built);
        out["ok"]         = built.ok();
        sendJson(res, out);
    }));

    server.Post("/api/executor/execute", guarded([&](const httplib::Request& req, httplib::Response& res) {
        BuildResult built = buildPlan(json::parse(req.body), session.catalog());
        json        out   = planReport(built);
        if (!built.ok()) {
            out["ok"]    = false;
            out["error"] = {{"code", "PlanInvalid"},
                            {"message", "The plan is invalid; fix the highlighted nodes."}};
            sendJson(res, out);
            return;
        }

        const auto started = std::chrono::steady_clock::now();
        execution::ExecutionEngine engine(&session.context());
        auto run = engine.execute(built.root.get());
        const auto elapsed = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - started).count();

        // DML and DDL have already hit the buffer pool, even if a later step failed.
        auto flushed = session.flush();

        if (run.isErr()) {
            out["ok"]    = false;
            out["error"] = {{"code", errorCodeName(run.error().code)},
                            {"message", run.error().message}};
            sendJson(res, out);
            return;
        }

        const auto& schema = built.root->outputSchema();
        json        rows   = json::array();
        const auto& result = run.value();
        for (std::size_t r = 0; r < result.size() && r < MAX_RESPONSE_ROWS; ++r) {
            json row = json::array();
            for (std::size_t c = 0; c < schema.columnCount(); ++c) {
                row.push_back(encodeValue(result[r].get(c), schema.columns()[c].type));
            }
            rows.push_back(std::move(row));
        }

        out["ok"]        = true;
        out["columns"]   = schemaToJson(schema);
        out["rows"]      = std::move(rows);
        out["rowCount"]  = result.size();
        out["truncated"] = result.size() > MAX_RESPONSE_ROWS;
        out["elapsedMs"] = elapsed;
        if (flushed.isErr()) {
            out["warning"] = "Flushing to disk failed: " + flushed.error().message;
        }
        sendJson(res, out);
    }));

    server.Post("/api/admin/reset", [&](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(session.mutex());
        auto reset = session.reset();
        if (reset.isErr()) {
            sendError(res, 500, PlanError(errorCodeName(reset.error().code), reset.error().message));
            return;
        }
        sendJson(res, {{"ok", true}});
    });

    const char* host = std::getenv("PLAYGROUND_HOST");
    const int   port = envInt("PLAYGROUND_PORT", 8080);
    std::cout << "DabbaDB playground backend listening on "
              << (host != nullptr ? host : "0.0.0.0") << ":" << port << std::endl;
    if (!server.listen(host != nullptr ? host : "0.0.0.0", port)) {
        std::cerr << "Failed to bind port " << port << "\n";
        return 1;
    }
    return 0;
}
