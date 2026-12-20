// src/client/include/client/statement_splitter.h
#pragma once

#include <string>
#include <vector>

namespace client {

struct SplitResult {
    // Each statement that is finished, with its terminating ';' and without the
    // whitespace around it.
    std::vector<std::string> statements;

    // What follows the last ';': the beginning of a statement that is still being typed,
    // or only whitespace and comments.
    std::string remainder;

    // True if `remainder` holds something other than whitespace and comments, i.e. the
    // REPL should keep reading rather than prompt for a new statement.
    bool pending = false;
};

// Cuts input at the ';'s that end a statement. A ';' inside a 'string', a "quoted
// identifier", a -- line comment or a /* block comment */ does not end one. Empty
// statements (";;") are dropped.
//
// This only understands SQL's lexical layer, not its grammar: whether a statement is
// valid is the server's call.
SplitResult splitStatements(const std::string& input);

} // namespace client
