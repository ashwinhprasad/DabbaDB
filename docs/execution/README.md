# Execution

The catalog answers "where does `users` live and what is in it." The heap access
method answers "hand me every live row." Nothing above them turned
*`SELECT name FROM users WHERE balance > 150`* into row movement — the closest
thing in the tree was a test,
`SystemCatalogTest.QueryExecutorLooksUpColumnByNameThenScansFirstRows`, which
hand-rolls the name resolution, the open, the scan and the projection in thirty
lines of test body.

The execution layer is that loop, factored into composable pieces. It contains no
parser and no optimizer: a plan tree arrives already built and already bound to
column *indices*, and the engine's only job is to run it.

```
                      ┌──────────────────────────┐
                      │        execution          │   plan nodes, executors,
                      │  (Volcano pull pipeline)  │   expressions, ExecutionContext
                      └──────┬────────────┬──────┘
        getTableInfo         │            │  TableHeap::open, insertRow,
                             ▼            │  updateRow, deleteRow, TableIterator
                      ┌──────────────┐    │
                      │   catalog     │    │
                      └──────┬───────┘    │
                             ▼            ▼
                      ┌──────────────────────────┐
                      │   access_method_heap      │   TableHeap, TableIterator
                      │   access_method_schema    │   Schema, Row, Value
                      └────────────┬─────────────┘
                                   │
                                  ...
```

This is the first layer that talks to two layers below it. That is deliberate
rather than a leak: the catalog is a *registration* service — it records that a
table exists and what shape it has, but never hands back an open `TableHeap`. So
execution resolves a name through the catalog once, at plan time, and then works
directly against the heap.

## The Volcano model

Every operator implements the same two-call protocol: `init()` once, then
`next()` until it reports exhaustion. Operators are chained into a tree that
mirrors the plan tree, and rows are *pulled* from the top. Only one row is ever in
flight, so a `SELECT` over a million-row table costs one row of memory — with the
deliberate exception of the DML operators, which must buffer (see
[executors.md](executors.md#the-halloween-problem)).

```
 drain loop        ProjectExecutor      FilterExecutor      SeqScanExecutor       TableHeap
     │                    │                   │                    │                  │
     │      init()        │                   │                    │                  │
     ├───────────────────▶├──────────────────▶├───────────────────▶│                  │
     │                    │                   │                    │  open() + begin()│
     │                    │                   │                    ├─────────────────▶│
     │                    │                   │                    │◀── TableIterator ┤
     │                    │                   │                    │                  │
     │     next(&t)       │                   │                    │                  │
     ├───────────────────▶│     next(&t)      │                    │                  │
     │                    ├──────────────────▶│     next(&t)       │                  │
     │                    │                   ├───────────────────▶│    it.row()      │
     │                    │                   │                    ├─────────────────▶│
     │                    │                   │ {1,"alice",100.0}  │◀──── Row ────────┤
     │                    │                   │◀───────────────────┤   rid {7,0}      │
     │                    │                   │                    │                  │
     │                    │                   │  (100.0 > 150.0)   │                  │
     │                    │                   │      = false       │                  │
     │                    │                   │  discard, pull again                  │
     │                    │                   ├───────────────────▶│    it.next()     │
     │                    │                   │  {2,"bob",250.0}   ├─────────────────▶│
     │                    │                   │◀───────────────────┤◀──── Row ────────┤
     │                    │                   │  (250.0 > 150.0)   │                  │
     │                    │                   │      = true        │                  │
     │                    │  {2,"bob",250.0}  │                    │                  │
     │                    │◀──────────────────┤    rid {7,1}       │                  │
     │                    │                   │                    │                  │
     │                    │ project [ #1 ]    │                    │                  │
     │  ok(true) {"bob"}  │ rid -> INVALID    │                    │                  │
     │◀───────────────────┤                   │                    │                  │
     │                    │                   │                    │                  │
     │     next(&t)       │     next(&t)      │     next(&t)       │    it.next()     │
     ├───────────────────▶├──────────────────▶├───────────────────▶├─────────────────▶│
     │                    │                   │                    │  !isValid()      │
     │     ok(false)      │     ok(false)     │     ok(false)      │                  │
     │◀───────────────────┤◀──────────────────┤◀───────────────────┤                  │
```

Three things this diagram is doing deliberately: only one row is materialized at a
time; the filter loops *internally* rather than returning a "no match" marker
upward; and exhaustion propagates from the bottom to the drain loop in a single
pass.

## Module layout

```
src/execution/
├── CMakeLists.txt                    # `execution` target
├── include/execution/
│   ├── tuple.h                       # Tuple: a Row plus the RID it came from
│   ├── value_compare.h               # compareValues, coerceTo, ValueCategory
│   ├── plan_common.h                 # TableRef, resolveTable, affectedRowsSchema
│   ├── execution_context.h           # ExecutionContext
│   ├── executor_factory.h            # buildExecutor()
│   ├── execution_engine.h            # ExecutionEngine
│   ├── expressions/                  # AbstractExpression + 5 subclasses
│   ├── plans/                        # AbstractPlanNode + 6 subclasses
│   ├── run_file.h                    # TempFile, RunWriter, RunReader (sort spill files)
│   └── executors/                    # AbstractExecutor + subclasses (incl. SortExecutor)
└── src/
```

`execution` depends on `catalog`, `access_method_heap`, `access_method_schema`
and `storage_buffer_pool`. It never opens a page guard itself.

## Detailed documentation

| Concept | Docs | Responsibility |
|---|---|---|
| Plan nodes | [plan-nodes.md](plan-nodes.md) | The declarative shape of a query: what to scan, filter, project, mutate |
| Expressions | [expressions.md](expressions.md) | Row → `Value` evaluation: columns, constants, comparisons, arithmetic, boolean logic |
| Executors | [executors.md](executors.md) | The `init()`/`next()` runtime that pulls rows through a plan |

## Error handling convention

Nothing throws. Every fallible operation returns a `storage::Result<T>`, and
`next()` distinguishes end-of-stream (`ok(false)`) from failure (`isErr()`) so
that an I/O error in the middle of a scan can never be mistaken for "no more
rows."

## Scope and future work

**What's implemented now:**

- Six executors: sequential scan, filter, projection, insert, update, delete.
- Five expression types: column reference, constant, comparison, boolean logic,
  arithmetic.
- Single-table pipelines of arbitrary depth, composed freely.
- DML with phase-separated Halloween safety, and `TableHeap::updateRow` beneath it.

**Explicitly out of scope (future work):**

- A SQL parser and binder; plans are built by hand today.
- Any optimizer, cost model, or cardinality estimate.
- Joins, aggregation, sort, limit, distinct.
- `NULL` and three-valued logic — the `Value` variant has no null alternative and
  the row format has no null bitmap.
- Index scans; every access path is a full table scan.
- Transactions and rollback. A DML pipeline that fails halfway leaves its
  completed writes in place (see
  [executors.md](executors.md#concurrency-caveat)).
- Vectorized or parallel execution; this is strictly row-at-a-time.
