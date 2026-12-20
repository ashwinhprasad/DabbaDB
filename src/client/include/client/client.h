// src/client/include/client/client.h
#pragma once

#include "client/types.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace client {

// A connection to one `dabbadb serve`. Calls may be made from any thread; the server
// runs statements one at a time.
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
    Reply<ExecuteOutcome> execute(const std::string& sql);

    // The registered tables, with their columns.
    Reply<std::vector<TableDescription>> listTables();

    // The registered tables plus the catalog's own.
    Reply<CatalogListing> describeCatalog();

private:
    struct Impl;
    explicit Client(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace client
