// src/main.cpp
//
// The `dabbadb` command line:
//
//   dabbadb serve   [--host H] [--port N] [--data-dir DIR]
//   dabbadb connect [--host H] [--port N] [-c SQL]
//
// Without the gRPC libraries (-DDABBADB_BUILD_SERVER=OFF) it is only a stub.
#include <iostream>

#ifdef DABBADB_BUILD_SERVER

#include "client/client.h"
#include "client/repl.h"
#include "database/database.h"
#include "server/server.h"

#include <pthread.h>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr const char* DEFAULT_HOST     = "127.0.0.1";
constexpr int         DEFAULT_PORT     = 7878;
constexpr const char* DEFAULT_DATA_DIR = "./dabbadb-data";

struct Args {
    std::string command;
    std::string host     = DEFAULT_HOST;
    int         port     = DEFAULT_PORT;
    std::string data_dir = DEFAULT_DATA_DIR;
    std::string sql;     // connect -c
    bool        has_sql  = false;
    bool        help     = false;
};

void printUsage(std::ostream& out) {
    out << "Usage:\n"
           "  dabbadb serve   [--host HOST] [--port PORT] [--data-dir DIR]\n"
           "  dabbadb connect [--host HOST] [--port PORT] [-c SQL]\n"
           "\n"
           "serve    Opens the database in DIR and serves it over gRPC until Ctrl-C.\n"
           "connect  Opens an interactive SQL prompt on a running server. With -c, runs\n"
           "         that statement (or several, separated by ';') and exits. If stdin is\n"
           "         not a terminal, runs the statements read from it.\n"
           "\n"
           "Options:\n"
           "  --host HOST      address to listen on / connect to      (default "
        << DEFAULT_HOST
        << ")\n"
           "  --port PORT      port; for serve, 0 picks a free one    (default "
        << DEFAULT_PORT
        << ")\n"
           "  --data-dir DIR   where the database lives, serve only   (default "
        << DEFAULT_DATA_DIR
        << ")\n"
           "  -c SQL           connect only: run SQL and exit\n"
           "  -h, --help       this text\n";
}

// Accepts `--name value` and `--name=value`. Returns false (after saying why) on a
// problem.
bool parseArgs(int argc, char** argv, Args& args) {
    if (argc < 2) {
        std::cerr << "Missing command: expected 'serve' or 'connect'.\n\n";
        printUsage(std::cerr);
        return false;
    }
    std::string first = argv[1];
    if (first == "-h" || first == "--help" || first == "help") {
        args.help = true;
        return true;
    }
    if (first != "serve" && first != "connect") {
        std::cerr << "Unknown command '" << first << "': expected 'serve' or 'connect'.\n\n";
        printUsage(std::cerr);
        return false;
    }
    args.command = first;

    for (int i = 2; i < argc; ++i) {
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
            if (!v) return false;
            char* end   = nullptr;
            long  port  = std::strtol(v->c_str(), &end, 10);
            if (v->empty() || *end != '\0' || port < 0 || port > 65535) {
                std::cerr << "Invalid port '" << *v << "': expected 0-65535.\n";
                return false;
            }
            args.port = static_cast<int>(port);
        } else if (name == "--data-dir" && args.command == "serve") {
            auto v = value();
            if (!v) return false;
            args.data_dir = *v;
        } else if (name == "-c" && args.command == "connect") {
            auto v = value();
            if (!v) return false;
            args.sql     = *v;
            args.has_sql = true;
        } else {
            std::cerr << "Unknown option '" << arg << "' for '" << args.command << "'.\n";
            return false;
        }
    }

    if (args.command == "connect" && args.port == 0) {
        std::cerr << "connect needs a real port, not 0.\n";
        return false;
    }
    return true;
}

int serve(const Args& args) {
    // Block the shutdown signals before any other thread exists, so every thread inherits
    // the mask and only the dedicated waiter below ever receives them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    db::Database::Options options;
    options.data_dir = args.data_dir;
    auto database    = db::Database::open(std::move(options));
    if (database.isErr()) {
        std::cerr << "Cannot open the database in " << args.data_dir << ": "
                  << database.error().message << "\n";
        return 1;
    }
    std::unique_ptr<db::Database> db = database.take();

    auto started = server::Server::start(*db, args.host, args.port);
    if (started.isErr()) {
        std::cerr << started.error().message << "\n";
        return 1;
    }
    std::unique_ptr<server::Server> server = started.take();

    std::cout << "DabbaDB " << server::VERSION << " serving " << args.data_dir << " on " << args.host
              << ":" << server->port() << "\nPress Ctrl-C to stop." << std::endl;

    // Polls rather than blocking in sigwait(), so it can also be told to stop if the
    // server ends by itself.
    std::atomic<bool> done{false};
    std::thread       waiter([&] {
        const timespec tick{0, 200'000'000};
        while (!done) {
            if (sigtimedwait(&signals, nullptr, &tick) > 0) {
                std::cout << "\nShutting down..." << std::endl;
                server->shutdown();
                return;
            }
        }
    });

    server->wait();
    done = true;
    waiter.join();

    server.reset();
    db.reset(); // flushes
    std::cout << "Stopped." << std::endl;
    return 0;
}

int connect(const Args& args) {
    auto connected = client::Client::connect(args.host, args.port);
    if (!connected.isOk()) {
        std::cerr << connected.error() << "\n";
        return 1;
    }
    std::unique_ptr<client::Client> client = connected.take();

    std::string history;
    if (const char* home = std::getenv("HOME"); home != nullptr) {
        history = (std::filesystem::path(home) / ".dabbadb_history").string();
    }
    auto source = client::makeStdinLineSource(history);
    client::Repl repl(*client, *source, std::cout, std::cerr);

    if (args.has_sql) {
        return repl.runScript(args.sql);
    }
    return repl.run();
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
    return args.command == "serve" ? serve(args) : connect(args);
}

#else

int main() {
    std::cerr << "This build has no server or client: configure with -DDABBADB_BUILD_SERVER=ON.\n";
    return 1;
}

#endif
