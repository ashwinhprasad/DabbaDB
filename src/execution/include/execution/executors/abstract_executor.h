// src/execution/include/execution/executors/abstract_executor.h
#pragma once

#include "access_method/schema/schema.h"
#include "execution/execution_context.h"
#include "execution/tuple.h"
#include "storage/common/result.h"

#include <memory>

namespace execution {

// One node of a running Volcano pipeline: init() once, then next() until it says
// there are no more rows. Rows move by pull, one at a time; no operator ever
// materializes an intermediate result set, except the DML operators, which must
// (see update_executor.h).
//
// WHY Result<bool> AND AN OUT-PARAM, rather than Result<std::optional<Tuple>>:
// next() has three outcomes -- error, exhausted, produced -- and this codebase
// has no exceptions, so all three must come back through the return value.
// Result<bool> splits them into two flat checks (isErr(), then value()) instead
// of the three-level unwrap an optional inside a Result needs, and the out-param
// lets a caller hoist one Tuple out of its pull loop and reuse its vector and
// string buffers rather than reallocating per row.
//
// CONTRACT:
//   - init() may be called again to rewind; every executor must rescan.
//   - next() before a successful init() fails with ExecutorNotInitialized.
//   - once next() has returned false, it keeps returning false.
//   - after next() returns an error the executor may be in any state, and must
//     not be retried.
//   - *out is only meaningful when next() returns ok(true). On ok(false) or an
//     error its contents are unspecified -- FilterExecutor, for one, pulls
//     discarded rows through the same buffer before reporting exhaustion.
//
// LIFETIME: an executor holds raw pointers into its plan node (and that node's
// expression trees) and into its ExecutionContext. Both must outlive it.
class AbstractExecutor {
public:
    using Ref = std::unique_ptr<AbstractExecutor>;

    virtual ~AbstractExecutor() = default;

    AbstractExecutor(const AbstractExecutor&)            = delete;
    AbstractExecutor& operator=(const AbstractExecutor&) = delete;

    // Prepares this executor and, recursively, its children.
    virtual storage::Result<void> init() = 0;

    // Produces the next tuple into *out and returns ok(true), or ok(false) once
    // exhausted. Read *out only when it returned ok(true).
    virtual storage::Result<bool> next(Tuple* out) = 0;

    // The shape of the tuples this executor produces. Always the owning plan
    // node's outputSchema(), so this costs nothing and cannot fail.
    virtual const access_method::Schema& outputSchema() const = 0;

protected:
    explicit AbstractExecutor(ExecutionContext* context) : context_(context) {}

    ExecutionContext* context() const { return context_; }

private:
    ExecutionContext* context_;
};

} // namespace execution
