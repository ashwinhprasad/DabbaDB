// src/web/include/web/assets.h
#pragma once

#include <cstddef>
#include <string_view>

namespace web {

// A file of the web UI, compiled into the binary (see cmake/embed_assets.cmake), so
// `dabbadb-web` is one file to copy and run.
struct Asset {
    std::string_view path;         // URL path, e.g. "/app.js"
    std::string_view content_type; // e.g. "application/javascript; charset=utf-8"
    std::string_view data;
};

// Generated at build time from src/web/assets/.
extern const Asset       EMBEDDED_ASSETS[];
extern const std::size_t EMBEDDED_ASSET_COUNT;

// The asset served at `path` ("/" is the index page), or nullptr.
const Asset* findAsset(std::string_view path);

} // namespace web
