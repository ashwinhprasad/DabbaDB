// src/client/src/statement_splitter.cpp
#include "client/statement_splitter.h"

#include <cctype>

namespace client {

namespace {

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end   = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

} // namespace

SplitResult splitStatements(const std::string& input) {
    SplitResult result;

    std::size_t start = 0;       // where the statement being read began
    bool        meaningful = false; // saw anything but whitespace and comments in it

    auto finish = [&](std::size_t end) {
        std::string text = trim(input.substr(start, end - start));
        if (meaningful) {
            result.statements.push_back(std::move(text));
        }
        start      = end;
        meaningful = false;
    };

    std::size_t i = 0;
    while (i < input.size()) {
        const char c = input[i];

        if (c == '-' && i + 1 < input.size() && input[i + 1] == '-') {
            while (i < input.size() && input[i] != '\n') {
                ++i;
            }
        } else if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
            const std::size_t close = input.find("*/", i + 2);
            i = close == std::string::npos ? input.size() : close + 2;
        } else if (c == '\'' || c == '"') {
            meaningful = true;
            ++i;
            // A doubled quote is an escaped quote and simply re-enters the loop.
            while (i < input.size() && input[i] != c) {
                ++i;
            }
            if (i < input.size()) {
                ++i;
            }
        } else if (c == ';') {
            ++i;
            if (meaningful) {
                finish(i);
            } else {
                start = i; // a stray ';' or a comment followed by ';': nothing to run
            }
        } else {
            if (!std::isspace(static_cast<unsigned char>(c))) {
                meaningful = true;
            }
            ++i;
        }
    }

    result.pending   = meaningful;
    result.remainder = input.substr(start);
    return result;
}

} // namespace client
