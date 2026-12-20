// src/web/include/web/routes.h
#pragma once

#include "web/api.h"

#include <httplib.h>

namespace web {

// Largest request body accepted (a SQL script), in bytes.
inline constexpr std::size_t MAX_REQUEST_BYTES = 4 * 1024 * 1024;

// Wires the JSON API (/api/...) and the embedded UI files onto `server`. `api` must
// outlive the server.
void installRoutes(httplib::Server& server, Api& api);

} // namespace web
