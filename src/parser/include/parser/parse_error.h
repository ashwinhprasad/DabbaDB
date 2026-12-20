// src/parser/include/parser/parse_error.h
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace parser {

// A position in the SQL text. Both are 1-based; `column` counts bytes.
struct SourcePos {
    std::size_t line   = 1;
    std::size_t column = 1;

    bool operator==(const SourcePos&) const = default;
};

struct ParseError {
    std::string message;
    SourcePos   pos;

    // "line:column: message"
    std::string toString() const {
        return std::to_string(pos.line) + ":" + std::to_string(pos.column) + ": " + message;
    }
};

// The parser's counterpart of storage::Result<T>: a value or a ParseError. It has its
// own type so the SQL front end does not depend on the storage engine's Error codes.
//
// Unlike storage::Result it converts implicitly from both anything convertible to T
// and from ParseError, so a function can `return error;` or `return value;` (even
// `return std::make_unique<Derived>()` for a ParseResult<unique_ptr<Base>>) without
// naming the result type. That keeps error propagation in the recursive descent code
// to one line.
template <typename T>
class ParseResult {
public:
    template <typename U,
              typename = std::enable_if_t<
                  std::is_convertible_v<U&&, T> &&
                  !std::is_same_v<std::decay_t<U>, ParseError> &&
                  !std::is_same_v<std::decay_t<U>, ParseResult>>>
    ParseResult(U&& value) : data_(T(std::forward<U>(value))) {}

    ParseResult(ParseError error) : data_(std::move(error)) {}

    static ParseResult ok(T value)       { return ParseResult(std::move(value)); }
    static ParseResult err(ParseError e) { return ParseResult(std::move(e)); }

    bool isOk()  const { return std::holds_alternative<T>(data_); }
    bool isErr() const { return std::holds_alternative<ParseError>(data_); }

    // Call isOk() before using these.
    const T&          value() const { return std::get<T>(data_); }
    T&&               take()        { return std::move(std::get<T>(data_)); }
    const ParseError& error() const { return std::get<ParseError>(data_); }

private:
    std::variant<T, ParseError> data_;
};

template <>
class ParseResult<void> {
public:
    ParseResult() = default;
    ParseResult(ParseError error) : error_(std::move(error)) {}

    static ParseResult ok()                { return ParseResult(); }
    static ParseResult err(ParseError e)   { return ParseResult(std::move(e)); }

    bool isOk()  const { return !error_.has_value(); }
    bool isErr() const { return  error_.has_value(); }

    const ParseError& error() const { return *error_; }

private:
    std::optional<ParseError> error_;
};

} // namespace parser
