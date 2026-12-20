// src/planner/include/planner/plan_error.h
#pragma once

#include "parser/parse_error.h"

#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace planner {

enum class PlanErrorKind {
    TableNotFound,    // FROM / INSERT / UPDATE / DELETE / DROP names a missing table, or a
                      // qualifier (`x.col`, `x.*`) names no table or alias in scope
    TableExists,      // CREATE TABLE of a table that already exists (without IF NOT EXISTS)
    ColumnNotFound,   // no such column in the table(s) in scope
    AmbiguousColumn,  // an unqualified column exists in more than one table in scope
    DuplicateAlias,   // two tables in one FROM share a name or alias
    DuplicateColumn,  // one column assigned twice in an UPDATE
    TypeMismatch,     // operand / assignment types are incompatible
    InvalidValue,     // right type, wrong value: out of range, too long, wrong arity,
                      // non-constant in VALUES, division by zero in a constant
    InvalidSchema,    // CREATE TABLE's column list is not a valid Schema
    Catalog,          // the catalog itself failed (I/O, corruption), not "not found"
    Unsupported,      // a construct the planner cannot express
};

const char* planErrorKindName(PlanErrorKind kind);

// A semantic error, located at the SQL text it is about. `pos` is the position of the
// offending AST node, so it can be reported exactly like a ParseError.
struct PlanError {
    PlanErrorKind     kind;
    std::string       message;
    parser::SourcePos pos;

    // "line:column: message"
    std::string toString() const {
        return std::to_string(pos.line) + ":" + std::to_string(pos.column) + ": " + message;
    }
};

// The planner's counterpart of parser::ParseResult<T>; same conversions, so error
// propagation stays one line.
template <typename T>
class PlanResult {
public:
    template <typename U,
              typename = std::enable_if_t<
                  std::is_convertible_v<U&&, T> &&
                  !std::is_same_v<std::decay_t<U>, PlanError> &&
                  !std::is_same_v<std::decay_t<U>, PlanResult>>>
    PlanResult(U&& value) : data_(T(std::forward<U>(value))) {}

    PlanResult(PlanError error) : data_(std::move(error)) {}

    static PlanResult ok(T value)       { return PlanResult(std::move(value)); }
    static PlanResult err(PlanError e)  { return PlanResult(std::move(e)); }

    bool isOk()  const { return std::holds_alternative<T>(data_); }
    bool isErr() const { return std::holds_alternative<PlanError>(data_); }

    // Call isOk() before using these.
    const T&         value() const { return std::get<T>(data_); }
    T&&              take()        { return std::move(std::get<T>(data_)); }
    const PlanError& error() const { return std::get<PlanError>(data_); }

private:
    std::variant<T, PlanError> data_;
};

template <>
class PlanResult<void> {
public:
    PlanResult() = default;
    PlanResult(PlanError error) : error_(std::move(error)) {}

    static PlanResult ok()               { return PlanResult(); }
    static PlanResult err(PlanError e)   { return PlanResult(std::move(e)); }

    bool isOk()  const { return !error_.has_value(); }
    bool isErr() const { return  error_.has_value(); }

    const PlanError& error() const { return *error_; }

private:
    std::optional<PlanError> error_;
};

} // namespace planner
