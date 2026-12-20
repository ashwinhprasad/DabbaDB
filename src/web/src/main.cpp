// src/web/src/main.cpp
//
// dabbadb-web [--host H] [--port N] [--server-host H] [--server-port N]
//
// A web UI for a database that `dabbadb serve` is already running: it connects to that
// server over gRPC and serves a Query page and a Catalog page over HTTP.
#include "client/client.h"
#include "web/api.h"
#include "web/routes.h"

#include <pthread.h>
#include <sys/socket.h>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr const char* DEFAULT_HOST        = "127.0.0.1";
constexpr int         DEFAULT_PORT        = 8080;
constexpr int         DEFAULT_SERVER_PORT = 7878;

struct Args {
    std::string host        = DEFAULT_HOST;
    int         port        = DEFAULT_PORT;
    std::string server_host = DEFAULT_HOST;
    int         server_port = DEFAULT_SERVER_PORT;
    bool        help        = false;
};

void printUsage(std::ostream& out) {
    out << "Usage: dabbadb-web [--host HOST] [--port PORT] [--server-host HOST] [--server-port PORT]\n"
           "\n"
           "Serves a web UI (query page and catalog page) for a database that\n"
           "`dabbadb serve` is already running.\n"
           "\n"
           "Options:\n"
           "  --host HOST          address the web UI listens on          (default "
        << DEFAULT_HOST
        << ")\n"
           "  --port PORT          port the web UI listens on             (default "
        << DEFAULT_PORT
        << ")\n"
           "  --server-host HOST   where `dabbadb serve` is               (default "
        << DEFAULT_HOST
        << ")\n"
           "  --server-port PORT   its port                               (default "
        << DEFAULT_SERVER_PORT
        << ")\n"
           "  -h, --help           this text\n"
           "\n"
           "There is no authentication: anyone who can reach the web UI can run any SQL.\n"
           "Keep --host on 127.0.0.1 unless the network is trusted.\n";
}

bool parsePort(const std::string& text, int& port) {
    char* end  = nullptr;
    long  port_value = std::strtol(text.c_str(), &end, 10);
    if (text.empty() || *end != '\0' || port_value < 1 || port_value > 65535) {
        std::cerr << "Invalid port '" << text << "': expected 1-65535.\n";
        return false;
    }
    port = static_cast<int>(port_value);
    return true;
}

// Accepts `--name value` and `--name=value`.
bool parseArgs(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            args.help = true;
            return true;
        }

        std::string                name(arg);
        std::optional<std::string> inline_value;
        if (const auto eq = arg.find('='); arg.substr(0, 2) == "--" && eq != std::string_view::npos) {
            name         = std::string(arg.substr(0, eq));
            inline_value = std::string(arg.substr(eq + 1));
        }
        auto value = [&]() -> std::optional<std::string> {
            if (inline_value) {
                return inline_value;
            }
            if (i + 1 < argc) {
                return std::string(argv[++i]);
            }
            std::cerr << "Option " << name << " needs a value.\n";
            return std::nullopt;
        };

        if (name == "--host") {
            auto v = value();
            if (!v) return false;
            args.host = *v;
        } else if (name == "--port") {
            auto v = value();
            if (!v || !parsePort(*v, args.port)) return false;
        } else if (name == "--server-host") {
            auto v = value();
            if (!v) return false;
            args.server_host = *v;
        } else if (name == "--server-port") {
            auto v = value();
            if (!v || !parsePort(*v, args.server_port)) return false;
        } else {
            std::cerr << "Unknown option '" << arg << "'.\n\n";
            printUsage(std::cerr);
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parseArgs(argc, argv, args)) {
        return 2;
    }
    if (args.help) {
        printUsage(std::cout);
        return 0;
    }

    // Block the shutdown signals before any other thread exists, so only the waiter
    // below receives them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    auto connected = client::Client::connect(args.server_host, args.server_port);
    if (!connected.isOk()) {
        std::cerr << connected.error() << "\nIs `dabbadb serve` running? Start it with:\n"
                  << "  dabbadb serve --port " << args.server_port << "\n";
        return 1;
    }
    std::unique_ptr<client::Client> database = connected.take();

    web::Api        api(*database);
    httplib::Server http;
    web::installRoutes(http, api);

    // httplib sets SO_REUSEPORT by default, which lets a second dabbadb-web bind the same
    // port and split the browser's requests between the two. A taken port must fail.
    http.set_socket_options([](socket_t sock) {
        int yes = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    });
    // Idle keep-alive connections hold up shutdown until they time out.
    http.set_keep_alive_timeout(1);

    if (!http.bind_to_port(args.host, args.port)) {
        std::cerr << "Cannot listen on " << args.host << ":" << args.port
                  << " (is the port taken?)\n";
        return 1;
    }

    std::cout << "DabbaDB web UI on http://" << args.host << ":" << args.port << "  (database server "
              << database->target() << ", version " << database->serverVersion()
              << ")\nPress Ctrl-C to stop." << std::endl;

    // Polls rather than blocking in sigwait(), so it can also be told to stop if the
    // HTTP server ends by itself.
    std::atomic<bool> done{false};
    std::thread       waiter([&] {
        const timespec tick{0, 200'000'000};
        while (!done) {
            if (sigtimedwait(&signals, nullptr, &tick) > 0) {
                std::cout << "\nShutting down..." << std::endl;
                http.stop();
                return;
            }
        }
    });

    http.listen_after_bind();
    done = true;
    waiter.join();
    return 0;
}
