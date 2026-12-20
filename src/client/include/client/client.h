// src/client/include/client/client.h
#pragma once

#include "client/types.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace client {

// A stateless transport to one server. Each caller supplies its transaction id;
// sharing this client between HTTP requests never shares transaction state.
class Client {
public:
    // Connects and checks the server answers. Fails if nothing is listening within
    // `timeout`.
    static Reply<std::unique_ptr<Client>> connect(const std::string& host, int port,
                                                  std::chrono::milliseconds timeout =
                                                      std::chrono::seconds(3));

    ~Client();

    Client(const Client&)            = delete;
    Client& operator=(const Client&) = delete;

    // "host:port"
    const std::string& target() const;
    const std::string& serverVersion() const;

    // Asks the server whether it is still there; returns its version. Unlike
    // serverVersion() this makes a call, so it notices a server that has gone away.
    Reply<std::string> ping();

    // Runs exactly one SQL statement. It has no deadline: a long query is allowed to
    // take as long as it takes.
    Reply<ExecuteOutcome> execute(const std::string& sql, uint64_t transaction_id = 0);

    // The registered tables, with their columns.
    Reply<std::vector<TableDescription>> listTables(uint64_t transaction_id = 0);

    // The registered tables plus the catalog's own.
    Reply<CatalogListing> describeCatalog(uint64_t transaction_id = 0);

private:
    struct Impl;
    explicit Client(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace client
