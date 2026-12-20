// src/execution/include/execution/predicate.h
#pragma once

#include "execution/expressions/abstract_expression.h"

namespace execution {

// Evaluates a BOOLEAN predicate against one row. An evaluation error PROPAGATES; it is never
// read as "no match" (see FilterExecutor::next for why). Fails with TypeMismatch if the
// predicate yields a non-BOOLEAN value for this row.
storage::Result<bool> evaluatePredicate(const AbstractExpression&    predicate,
                                        const access_method::Row&    row,
                                        const access_method::Schema& schema);

} // namespace execution
