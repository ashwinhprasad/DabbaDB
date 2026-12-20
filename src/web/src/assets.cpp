// src/web/src/assets.cpp
#include "web/assets.h"

namespace web {

const Asset* findAsset(std::string_view path) {
    if (path == "/") {
        path = "/index.html";
    }
    for (std::size_t i = 0; i < EMBEDDED_ASSET_COUNT; ++i) {
        if (EMBEDDED_ASSETS[i].path == path) {
            return &EMBEDDED_ASSETS[i];
        }
    }
    return nullptr;
}

} // namespace web
