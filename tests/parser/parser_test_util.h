// tests/parser/parser_test_util.h
#pragma once

#include "parser/ast.h"
#include "parser/parser.h"

#include <string>
#include <variant>

namespace parser_test {

// The S-expression of `sql`, or "ERROR <line:col: message>" if it does not parse. A
// failing parse therefore shows up as a readable string mismatch rather than a crash.
inline std::string sexp(const std::string& sql) {
    auto result = parser::parse(sql);
    if (result.isErr()) {
        return "ERROR " + result.error().toString();
    }
    return parser::toString(result.value());
}

inline std::string exprSexp(const std::string& sql) {
    auto result = parser::parseExpression(sql);
    if (result.isErr()) {
        return "ERROR " + result.error().toString();
    }
    return parser::toString(*result.value());
}

// The error message with its position, or "OK" if `sql` parsed.
inline std::string errorOf(const std::string& sql) {
    auto result = parser::parse(sql);
    return result.isErr() ? result.error().toString() : "OK";
}

inline std::string exprErrorOf(const std::string& sql) {
    auto result = parser::parseExpression(sql);
    return result.isErr() ? result.error().toString() : "OK";
}

// Parses `sql` and returns it as statement type T. The caller must first check that
// the result is ok via the returned pointer being non-null.
template <typename T>
inline const T* as(const parser::ParseResult<parser::Statement>& result) {
    return result.isOk() ? std::get_if<T>(&result.value()) : nullptr;
}

} // namespace parser_test
