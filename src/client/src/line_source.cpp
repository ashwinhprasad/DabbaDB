// src/client/src/line_source.cpp
#include "client/line_source.h"

#include <unistd.h>

#include <csignal>
#include <iostream>

#ifdef DABBADB_HAVE_READLINE
#include <readline/history.h>
#include <readline/readline.h>
#endif

namespace client {

namespace {

class GetlineSource final : public LineSource {
public:
    Read read(const std::string& prompt) override {
        if (interactive()) {
            std::cout << prompt << std::flush;
        }
        Read result;
        if (std::getline(std::cin, result.text)) {
            result.kind = Read::Kind::Line;
        }
        return result;
    }

    bool interactive() const override { return ::isatty(STDIN_FILENO) != 0; }
};

#ifdef DABBADB_HAVE_READLINE

volatile std::sig_atomic_t g_interrupted = 0;

void onSigint(int) { g_interrupted = 1; }

// readline calls this about ten times a second while it waits for a key. The signal
// handler only sets a flag; the real work happens here, on readline's own stack, where
// it is safe: empty the line and tell readline it is finished.
int checkInterrupt() {
    if (g_interrupted != 0) {
        rl_replace_line("", 0);
        rl_done = 1;
    }
    return 0;
}

class ReadlineSource final : public LineSource {
public:
    explicit ReadlineSource(std::string history_file) : history_file_(std::move(history_file)) {
        using_history();
        stifle_history(1000);
        if (!history_file_.empty()) {
            read_history(history_file_.c_str());
        }

        rl_catch_signals = 0; // Ctrl-C is ours: it cancels the statement, not the process
        rl_event_hook    = checkInterrupt;

        struct sigaction action {};
        action.sa_handler = onSigint;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, nullptr);
    }

    ~ReadlineSource() override {
        if (!history_file_.empty()) {
            write_history(history_file_.c_str());
        }
        rl_event_hook = nullptr;
    }

    Read read(const std::string& prompt) override {
        g_interrupted = 0;
        char* line    = readline(prompt.c_str());

        Read result;
        if (g_interrupted != 0) {
            g_interrupted = 0;
            std::free(line);
            result.kind = Read::Kind::Interrupted;
            return result;
        }
        if (line == nullptr) {
            return result; // Eof
        }
        result.kind = Read::Kind::Line;
        result.text = line;
        std::free(line);
        return result;
    }

    void remember(const std::string& statement) override {
        // One history entry per statement, on one line, so the up arrow brings back the
        // whole thing.
        std::string flat;
        for (char c : statement) {
            flat.push_back(c == '\n' || c == '\r' ? ' ' : c);
        }
        HIST_ENTRY* last = history_length > 0 ? history_get(history_length) : nullptr;
        if (last == nullptr || flat != last->line) {
            add_history(flat.c_str());
        }
    }

    bool interactive() const override { return true; }

private:
    std::string history_file_;
};

#endif // DABBADB_HAVE_READLINE

} // namespace

std::unique_ptr<LineSource> makeStdinLineSource(const std::string& history_file) {
#ifdef DABBADB_HAVE_READLINE
    if (::isatty(STDIN_FILENO) != 0) {
        return std::make_unique<ReadlineSource>(history_file);
    }
#else
    (void)history_file;
#endif
    return std::make_unique<GetlineSource>();
}

} // namespace client
