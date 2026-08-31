// src/execution/include/execution/tuple.h
#pragma once

#include "access_method/heap/rid.h"
#include "access_method/schema/row.h"

namespace execution {

// The unit that flows between executors.
//
// The RID travels alongside the Row for the whole length of a pipeline, so that
// a DML executor sitting above a Filter still knows which physical record each
// output row came from. That is what makes
// SeqScan -> Filter -> Delete expressible at all.
//
// Rows with no physical identity -- a ProjectExecutor's computed output, a DML
// executor's affected-row-count row -- leave `rid` at its default
// INVALID_LOGICAL_PAGE_ID sentinel, and it must not be used.
struct Tuple {
    access_method::Row row;
    access_method::RID rid;
};

} // namespace execution
