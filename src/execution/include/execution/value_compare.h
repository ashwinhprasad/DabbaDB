// src/execution/include/execution/value_compare.h
#pragma once

#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "storage/common/result.h"

#include <string>

namespace execution {

// Values fall into three mutually incomparable categories. Comparing across
// categories is an error, never a silent ordering.
enum class ValueCategory {
    Numeric, // INT32, INT64, DOUBLE
    Boolean, // BOOLEAN
    String,  // CHAR, VARCHAR
};

ValueCategory categoryOf(const access_method::Value& value);
ValueCategory categoryOf(access_method::ColumnType type);

// A human-readable name for a value's runtime type, for error messages.
std::string typeNameOf(const access_method::Value& value);
std::string typeNameOf(access_method::ColumnType type);

// Three-way comparison, normalized to -1, 0 or +1.
//
// IMPORTANT: never use operator< or operator== on access_method::Value directly.
// std::variant's relational operators compare the ALTERNATIVE INDEX first, so
// Value{int64_t{1}} < Value{int32_t{2}} is false -- index 1 loses to index 0
// before the payloads are ever looked at. This function exists so that mistake
// cannot be made by accident.
//
// Promotion rules within ValueCategory::Numeric:
//   - both integral (INT32/INT64)  -> widened to int64_t, compared exactly
//   - either side DOUBLE           -> both widened to double. Integers beyond
//                                     2^53 lose precision; a known and accepted
//                                     limit of this engine
//   - BOOLEAN vs BOOLEAN           -> false < true
//   - String vs String             -> byte-wise lexicographic. CHAR values are
//                                     already trimmed of their padding by
//                                     Row::deserialize, so padding is never seen
//
// Fails with TypeMismatch for any cross-category pair, naming both types. There
// are no NULLs in this engine, so there is no third outcome.
storage::Result<int> compareValues(const access_method::Value& lhs,
                                    const access_method::Value& rhs);

// Converts `value` to the exact Value alternative that `target` stores, so that
// it can be written into a row. Widening and narrowing between INT32, INT64 and
// DOUBLE is allowed; CHAR and VARCHAR both accept a string unchanged; BOOLEAN
// accepts only a bool. Anything else fails with TypeMismatch.
//
// This is what lets a planner write `SET balance = 100` against a DOUBLE column
// without the caller having to spell the literal's type exactly.
storage::Result<access_method::Value> coerceTo(const access_method::Value& value,
                                                access_method::ColumnType   target);

} // namespace execution
