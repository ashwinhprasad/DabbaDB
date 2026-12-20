// src/execution/src/predicate.cpp
#include "execution/predicate.h"

#include "execution/value_compare.h"

#include <variant>

namespace execution {

using storage::Error;
using storage::Result;

Result<bool> evaluatePredicate(const AbstractExpression&    predicate,
                               const access_method::Row&    row,
                               const access_method::Schema& schema) {
    auto value = predicate.evaluate(row, schema);
    if (value.isErr()) {
        return Result<bool>::err(value.error());
    }
    if (!std::holds_alternative<bool>(value.value())) {
        return Result<bool>::err(Error::typeMismatch(
            "A predicate must evaluate to BOOLEAN, but it produced "
            + typeNameOf(value.value())));
    }
    return Result<bool>::ok(std::get<bool>(value.value()));
}

} // namespace execution
