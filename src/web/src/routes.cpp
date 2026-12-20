// src/web/src/routes.cpp
#include "web/routes.h"

#include "web/assets.h"
#include "web/json_codec.h"

namespace web {

namespace {

void send(httplib::Response& out, const Response& response) {
    out.status = response.status;
    out.set_header("Cache-Control", "no-store");
    out.set_content(response.body, response.content_type);
}

} // namespace

void installRoutes(httplib::Server& server, Api& api) {
    server.set_payload_max_length(MAX_REQUEST_BYTES);

    server.Get("/api/health", [&api](const httplib::Request&, httplib::Response& out) {
        send(out, api.health());
    });
    server.Get("/api/catalog", [&api](const httplib::Request& request, httplib::Response& out) {
        send(out, api.catalog(request.get_param_value("transaction_id")));
    });
    server.Post("/api/execute", [&api](const httplib::Request& request, httplib::Response& out) {
        send(out, api.execute(request.body));
    });

    // Anything else under /api is a mistake, not a page.
    server.Get("/api/.*", [](const httplib::Request&, httplib::Response& out) {
        out.status = 404;
        out.set_content(dump(nlohmann::json{{"error", errorJson("request", "NotFound", "No such endpoint")}}),
                        "application/json; charset=utf-8");
    });

    // The UI. The files are compiled in and small, so they are sent straight from memory.
    server.Get(R"(/.*)", [](const httplib::Request& request, httplib::Response& out) {
        const Asset* asset = findAsset(request.path);
        if (asset == nullptr) {
            out.status = 404;
            out.set_content("Not found", "text/plain; charset=utf-8");
            return;
        }
        out.set_header("Cache-Control", "no-cache");
        out.set_content(std::string(asset->data), std::string(asset->content_type));
    });
}

} // namespace web
