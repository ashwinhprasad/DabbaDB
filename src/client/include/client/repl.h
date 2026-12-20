// src/client/include/client/repl.h
#pragma once

#include "client/client.h"
#include "client/line_source.h"

#include <iosfwd>
#include <string>

namespace client {

// The interactive loop: read lines, cut them into statements at ';', send each to the
// server and print what comes back.
//
//   dabbadb> SELECT *
//        ...>   FROM customers;
//
// Lines starting with a backslash, typed where a statement would start, are commands
// for the REPL itself:
//
//   \q  \quit    leave
//   \?  \help    list the commands
//   \dt          list tables
//   \d TABLE     describe one table
//
// Ctrl-C abandons the statement being typed; Ctrl-D (end of input) leaves.
class Repl {
public:
    // `out` gets results, `err` gets errors. None of them are owned.
    Repl(Client& client, LineSource& source, std::ostream& out, std::ostream& err);
    ~Repl();

    // Reads until end of input or \q. Returns the process exit status: 0 normally. When
    // input is not a terminal (a piped script) it stops at the first failing statement
    // and returns 1, so scripts can rely on the status.
    int run();

    // Runs the statements in `sql` and returns an exit status, the same way: 0 if all
    // succeeded, 1 at the first that did not. A last statement missing its ';' still runs.
    int runScript(const std::string& sql);

private:
    enum class Step { Ok, Failed, Quit };

    Step runStatement(const std::string& statement);
    Step runCommand(const std::string& line);
    void printHelp();

    Client&       client_;
    LineSource&   source_;
    std::ostream& out_;
    std::ostream& err_;
    uint64_t transaction_id_ = 0;
};

} // namespace client
