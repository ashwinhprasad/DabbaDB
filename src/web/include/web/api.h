// src/web/include/web/api.h
#pragma once

#include "client/client.h"

#include <string>

namespace web {

// What an endpoint answers with. Kept free of any HTTP library so the handlers can be
// tested by calling them.
struct Response {
    int         status = 200;
    std::string body;                       // JSON
    std::string content_type = "application/json; charset=utf-8";
};

// The JSON API of `dabbadb-web`: each method is one endpoint, translating between JSON
// and a client::Client connected to a running `dabbadb serve`.
//
// Statement errors (bad SQL, unknown table, ...) are data and come back with status 200,
// the same as over gRPC; a non-2xx status means the request was malformed (400) or the
// server could not be reached (502).
//
// Thread safety: as client::Client's. The HTTP layer calls these from several threads.
class Api {
public:
    // `client` must outlive the Api.
    explicit Api(client::Client& client) : client_(client) {}

    // GET /api/health
    //   {"connected": bool, "server": "host:port", "server_version": "0.1", "error": "..."}
    // Always 200: "not connected" is an answer, not a failure of this endpoint.
    Response health();

    // POST /api/execute   {"sql": "...", "transaction_id": "123"}
    // "transaction_id" is optional and a decimal string (64-bit ids do not fit a JSON
    // number in JavaScript). Without it each statement is its own transaction. The answer
    // carries the id still open after the last statement, "0" when none is.
    // Runs the statements in `sql` in order and stops at the first one that fails, like
    // `dabbadb connect -c`. Answers
    //   {"outcomes": [{"sql": "...", "result": {...}} | {"sql": "...", "error": {...}}]}
    // See json_codec.h for the shape of result and error.
    Response execute(const std::string& request_body);

    // GET /api/catalog[?transaction_id=123]
    //   {"tables": [table...], "system_tables": [table...]}
    // With a transaction id the listing is read inside that transaction.
    Response catalog(const std::string& transaction_id = "");

private:
    client::Client& client_;
};

} // namespace web
