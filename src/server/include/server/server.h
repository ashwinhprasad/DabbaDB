// src/server/include/server/server.h
#pragma once

#include "database/database.h"
#include "storage/common/result.h"

#include <memory>
#include <string>

namespace server {

inline constexpr const char* VERSION = "0.1";

// A gRPC front for one Database. Calls are handled on gRPC's own threads; Database
// serializes them.
class Server {
public:
    // Binds host:port and starts serving at once. Port 0 asks the OS for a free one:
    // see port(). `database` must outlive the Server.
    static storage::Result<std::unique_ptr<Server>> start(db::Database& database,
                                                          const std::string& host, int port);

    // Stops accepting calls and waits for the ones in flight.
    ~Server();

    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    // The port actually bound.
    int port() const;

    // Stops serving: in-flight calls get a short grace period, then are cancelled.
    // wait() returns after this. Safe to call more than once.
    void shutdown();

    // Blocks until shutdown() is called, from any thread.
    void wait();

private:
    struct Impl;
    explicit Server(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace server
