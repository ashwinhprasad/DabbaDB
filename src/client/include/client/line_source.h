// src/client/include/client/line_source.h
#pragma once

#include <memory>
#include <string>

namespace client {

// Where the REPL gets its input from. Behind an interface so the REPL can be driven by a
// script in tests, and so line editing (GNU readline) stays out of its logic.
class LineSource {
public:
    struct Read {
        enum class Kind { Line, Eof, Interrupted };
        Kind        kind = Kind::Eof;
        std::string text; // for Kind::Line, without the trailing newline
    };

    virtual ~LineSource() = default;

    // Shows `prompt` (if the input is interactive) and reads one line. Interrupted means
    // the user pressed Ctrl-C at the prompt: whatever they had typed is gone.
    virtual Read read(const std::string& prompt) = 0;

    // Offers a finished statement for recall with the up arrow. A no-op if the source
    // keeps no history.
    virtual void remember(const std::string& statement) { (void)statement; }

    // True if a person is typing: the REPL then prints a banner and prompts.
    virtual bool interactive() const = 0;
};

// Reads standard input. If it is a terminal and GNU readline was available at build
// time, the user gets line editing and a history file; otherwise it is plain getline.
//
// At most one may exist at a time (readline is global state).
std::unique_ptr<LineSource> makeStdinLineSource(const std::string& history_file);

} // namespace client
