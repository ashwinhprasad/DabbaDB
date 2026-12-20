# Executors

Module: `execution` · Headers:
[abstract_executor.h](/src/execution/include/execution/executors/abstract_executor.h),
[execution_context.h](/src/execution/include/execution/execution_context.h),
[tuple.h](/src/execution/include/execution/tuple.h),
[seq_scan_executor.h](/src/execution/include/execution/executors/seq_scan_executor.h),
[filter_executor.h](/src/execution/include/execution/executors/filter_executor.h),
[project_executor.h](/src/execution/include/execution/executors/project_executor.h),
[insert_executor.h](/src/execution/include/execution/executors/insert_executor.h),
[update_executor.h](/src/execution/include/execution/executors/update_executor.h),
[delete_executor.h](/src/execution/include/execution/executors/delete_executor.h),
[execution_engine.h](/src/execution/include/execution/execution_engine.h)
· Depends on: `catalog`, `access_method_heap`, `access_method_schema`,
`storage_buffer_pool`

One executor per plan node; the executor tree mirrors the plan tree; rows move by
*pull*. This document covers the protocol they all share, the three that read,
the three that write, and the one problem that shaped all three writers.

## The Volcano protocol

```cpp
class AbstractExecutor {
public:
    using Ref = std::unique_ptr<AbstractExecutor>;

    virtual ~AbstractExecutor() = default;

    virtual storage::Result<void> init() = 0;
    virtual storage::Result<bool> next(Tuple* out) = 0;
    virtual const access_method::Schema& outputSchema() const = 0;
};
```

The contract, in full:

1. `init()` prepares this executor and, recursively, its children. It may be
   called again to rewind, and every executor must rescan from the beginning.
2. `next()` before a successful `init()` fails with `ExecutorNotInitialized`.
3. `next()` writes a tuple into `*out` and returns `ok(true)`, or returns
   `ok(false)` once exhausted.
4. `*out` is meaningful **only** when `next()` returned `ok(true)`. On `ok(false)`
   or an error its contents are unspecified — `FilterExecutor`, for one, pulls
   discarded rows through the same buffer before it reports exhaustion.
5. Once `next()` has returned `false`, it keeps returning `false`.
6. After `next()` returns an error the executor may be in any state, and must not
   be retried.

**Why `Result<bool>` with an out-parameter, rather than
`Result<std::optional<Tuple>>`?** `next()` has three outcomes — error, exhausted,
produced — and this codebase has no exceptions, so all three must come back
through the return value. `Result<bool>` splits them into two flat checks
(`isErr()`, then `value()`) instead of the three-level unwrap an optional inside a
`Result` requires. The out-parameter additionally lets a caller hoist one `Tuple`
out of its pull loop and reuse its vector and string buffers rather than
reallocating per row.

See [the sequence diagram in the module README](README.md#the-volcano-model) for
how a pull travels down a three-deep pipeline and back.

**LIFETIME:** an executor holds raw pointers into its plan node (and that node's
expression trees) and into its `ExecutionContext`. Both must outlive it.

## ExecutionContext

```cpp
class ExecutionContext {
public:
    ExecutionContext(storage::BufferPoolManager& buffer_pool,
                     catalog::SystemCatalog&     catalog);
    // non-copyable, non-movable

    storage::BufferPoolManager& bufferPool();
    catalog::SystemCatalog&     catalog();

    storage::Result<access_method::TableHeap*> tableHeap(const TableRef& table_ref);
};
```

The buffer pool and catalog are held by reference: executors are short-lived and
the engine outlives them, and a reference keeps the constructor honest about the
fact that the context owns neither.

The `TableHeap` cache is different, and it is worth being explicit that it is
**a correctness requirement, not an optimization**:

> `TableHeap` caches `last_page_id_`, and `appendNewDataPage()` unconditionally
> rewrites that page's next-page link. If two `TableHeap` objects are open on the
> same table, the first time one of them appends a page the other's cached id goes
> stale — and its next append overwrites a next-pointer that already points
> somewhere, silently truncating the chain and orphaning every page the first one
> added.

So a DML executor and the scan beneath it must share one `TableHeap` instance, and
the context is where that instance lives, keyed by `table_id`. Heaps are handed
out as raw non-owning pointers into a `std::unordered_map`, which is node-based
and keeps those pointers valid across insertion — a `std::vector` would not.

The corollary: only one `ExecutionContext` may be live against a database at a
time. It is not thread-safe; use one per thread, per query.

## Tuples and RIDs

```cpp
struct Tuple {
    access_method::Row row;
    access_method::RID rid;
};
```

The RID travels alongside the row for the whole length of a pipeline. That is what
makes `SeqScan → Filter → Delete` expressible at all: by the time the delete sees
a row, the scan that read it is three calls away.

| Executor | RID on emitted tuples |
|---|---|
| `SeqScanExecutor` | the row's real `RID` |
| `FilterExecutor` | passed through from the child, unchanged |
| `ProjectExecutor` | **invalid** — a computed row has no storage identity |
| `InsertExecutor` / `UpdateExecutor` / `DeleteExecutor` | invalid — they emit a single count row |

Stated plainly, because it constrains what plans are legal: **`UpdatePlanNode` and
`DeletePlanNode` require a RID-bearing child**, so a `DELETE` cannot sit above a
`Project`. Both plan nodes reject such a child at construction time rather than
letting the executor tombstone whatever `RID{}` happens to address.

## The read-path executors

### SeqScanExecutor

`init()` fetches the shared `TableHeap` from the context, cross-checks its schema,
and takes `heap->begin()`. `next()` reads the current row, records
`iterator_.rid()`, advances, and returns. Tombstoned slots are skipped by
`TableIterator`, not here.

The schema cross-check is worth its two lines: the plan's schema came from
`dabbadb_columns`, the heap's came from the table's own header page. They are written
at different times by different code paths, so a disagreement means the catalog
and the table have drifted apart and every column index in the plan is suspect.
That fails with `CatalogCorrupted`.

> ⚠ **Lifetime rule.** `TableIterator` holds a raw `const Schema*` pointing into
> the `TableHeap` (see
> [table_iterator.h](/src/access_method/heap/include/access_method/heap/table_iterator.h)).
> Because the heap is owned by the `ExecutionContext`, it outlives both the
> iterator and the executor. Had `init()` opened a *local* `TableHeap` instead, the
> iterator would dangle the moment `init()` returned — a use-after-free that only
> shows up under ASan, or once a scan crosses onto its second page.

`TableIterator` is implicitly copy-assignable, so re-`init()` is a plain
`iterator_ = heap_->begin()` and rescanning costs nothing.

### FilterExecutor

`next()` pulls from its child in a loop, evaluating the predicate against the
child's output schema, and returns the first tuple that yields `true`. Non-matching
tuples are discarded internally rather than surfaced as a "no match" marker.

**An evaluation error propagates.** It is not read as "this row did not match."
Swallowing it would turn a type error into a silently empty result set, which is
the worst possible failure mode for a query engine — the caller gets a plausible
answer and no indication anything went wrong.

The predicate's `returnType()` was already checked to be `BOOLEAN` when the plan
was built, but a runtime check remains, because a `ColumnValueExpression` only
knows its column's *declared* type.

### ProjectExecutor

Evaluates one expression per output column against each input tuple, in order,
into a fresh `Row`. Expressions are bound against the **child's output schema**,
not this node's — which matters as soon as a filter sits above a projection, since
the filter's column indices then refer to the projected columns.

The output RID is reset to its invalid sentinel; see
[Tuples and RIDs](#tuples-and-rids).

### NestedLoopJoinExecutor

Block nested loop join. It buffers up to `blockSize()` left tuples, scans the right
child once against the whole block, then loads the next block and rewinds the right
child with `init()`. The right child is scanned `ceil(|left| / block_size)` times
instead of once per left tuple. A "block" is a tuple count, since executors never
see buffer-pool pages.

Each pair is concatenated into one row, evaluated against the join's output schema,
and emitted if the predicate is true (always, with no predicate). Predicate errors
propagate, as in `FilterExecutor`. An empty left child never scans the right.

Output order is not specified: within a block it is grouped by right tuple. The
output RID is cleared.

### SortExecutor

External merge sort, and the first **pipeline-breaking** executor: it cannot emit
a tuple until it has consumed its whole child. `init()` only rewinds the child;
the sort runs lazily inside the first `next()`:

1. **Run generation** -- pull `runSize()` tuples, stable-sort them in memory, write
   them to a temp file as one sorted run. Repeat until the child is exhausted.
2. **K-way merge** -- while more than one run remains, merge groups of
   `mergeFanIn()` runs into one with a min-heap. Ties go to the earlier run, so the
   sort is stable. Input runs are deleted as soon as they are merged.
3. **Output buffer** -- the surviving run file *is* the sorted output, held on disk.
   `next()` serves tuples from an in-memory batch of `runSize()` tuples and refills
   it from the file when it runs out.

An empty input creates no files. Sort keys are expressions evaluated against the
child's schema; a comparison error (e.g. mixed-category keys) cannot be returned
from a `std::sort` comparator, so it is parked and surfaced right after the sort.
The RID is preserved through the run files.

**Cleanup.** Every temp file is owned by a `TempFile` (RAII, `run_file.h`).
Files are removed when the output file has been read to its end, when `next()`
returns `false`, when `next()` fails, on `init()` (rewind), and in the destructor
(a parent that stops pulling early). Run files live in `ExecutionContext::tempDir()`
(`<data_dir>/tmp` for a `Database`, wiped when the database opens, which removes
leftovers from a crash). They bypass the buffer pool and page directory on purpose:
spill traffic would evict table pages.

### GroupByExecutor

Runs a `GroupByPlanNode`, which is `GroupBy(Sort(child))`: the sort delivers the tuples
ordered by the key columns, so each group is one run of equal keys. The executor keeps
one accumulator per aggregate, and emits a row (keys, then aggregates) whenever the key
changes and once more at the end. Memory use is one group, whatever the input size,
because `SortExecutor` does the spilling.

With no keys there is no sort: the whole input is one group and exactly one row is
produced. If that input is empty, `COUNT`s give 0; any other aggregate has no value to
return and the executor fails with `InvalidRow`. With keys, an empty input gives no
rows. The output RID is cleared. Keys are compared with `compareValues`.

## The write-path executors

All three share one shape: `init()` resolves the table and **drains its child
completely** into a buffer; the first `next()` applies every write and emits a
single row holding the affected-row count; the second `next()` returns `false`.

Emitting a count row rather than exposing a plain counter keeps DML inside the
same `next()` contract as everything else, so `ExecutionEngine::execute()` needs no
special case, and a later `RETURNING` clause or a projection stacked on top has
somewhere to attach.

### CreateTableExecutor

Not a read or a write of rows but a DDL step, running on the first `next()`: it
checks the catalog for the name (`DuplicateTable` if present), calls
`TableHeap::create`, then `SystemCatalog::registerTable`, and emits one
`affected_rows` row holding 0. The duplicate check comes first so a failure does not
allocate pages nothing references. The new `TableHeap` is discarded rather than
cached: `ExecutionContext` opens the one authoritative heap on first use.

### InsertExecutor

Inserts either the plan's literal rows or every row its child produced. Each value
is passed through
[`coerceTo`](expressions.md#type-rules) first, so a planner can supply
`int32_t{5}` for a `DOUBLE` column without spelling the literal's type exactly.
Serialization and length validation are delegated to `TableHeap::insertRow`, so
`InvalidRow` and `RecordTooLarge` come straight from
[schema.md](../access_method/schema.md).

### DeleteExecutor

Tombstones each buffered RID via `TableHeap::deleteRow`. A RID that is no longer
live — something removed it between `init()` and the write phase — fails with
`RecordNotFound`.

### UpdateExecutor

For each buffered tuple, starts from the old row, evaluates every `SET` clause
**against that old row**, coerces each result to its column's type, and writes the
whole row back through `TableHeap::updateRow`.

Evaluating against the old row is SQL semantics, and it is observable:
`SET a = b, b = a` swaps the two columns rather than duplicating one.

`TableHeap::updateRow` rewrites in place whenever the new record fits its existing
slot, which for a schema with no `VARCHAR` column is always. Otherwise the row
relocates and its RID changes — see
[heap.md](../access_method/heap.md#updaterow).

## The Halloween problem

This is why all three write-path executors buffer.

`heap_page::insertRecord` reuses the earliest tombstoned slot with enough room,
and `TableHeap::insertRow` always appends to the table's last page. So a row that
relocates during an update can land *ahead of* the scan cursor still walking the
table:

```
  Naive single-phase update, scan cursor walking the page chain:

   page 0                              page 1 (last page, append target)
  ┌──────┬──────┬──────┬──────┐       ┌──────┬────────────────────────┐
  │ r0   │ r1   │ r2   │ r3   │  ───▶ │ r4   │      free space         │
  └──────┴──────┴──────┴──────┘       └──────┴────────────────────────┘
     ▲
     │ cursor at r0: predicate matches, rewrite r0
     │   -> the new value doesn't fit the slot -> insert + tombstone
     │   -> the new copy lands at page 1, slot 1  (AHEAD of the cursor)
     │
     └──▶ the cursor eventually reaches page 1 slot 1, sees the row it already
          updated, finds the predicate STILL matches, and updates it again.
          With a predicate the update cannot falsify, this never terminates and
          the table grows until OutOfSpace.
```

The fix is phase separation, stated as a rule:

> **`init()` drains the child completely before a single byte is written;
> `next()` applies the mutations to that frozen set.**

The read phase is provably finished before the write phase begins, so no row can
be visited twice — and crucially, that holds without any assumption about physical
layout. The in-place path in `TableHeap::updateRow` is a real second line of
defence (a fixed-size schema never relocates at all), but it is an optimization,
not the fix: the growing path still relocates and would still re-expose the row.

The cost is `O(matching rows)` of memory. That is the standard pre-MVCC trade-off;
the streaming alternatives — a RID snapshot, or a highest-RID-visited watermark —
are not worth their complexity here.

The same reasoning covers `INSERT INTO t SELECT * FROM t`: `insertRow` appends to a
page the scan below has not reached yet, so a streaming insert would read back its
own writes forever.

Four tests pin this down, and
[`collectAll`](/tests/execution/executor_test.cpp) caps every drain at
`MAX_TUPLES_DRAINED` so that a regression fails in milliseconds instead of hanging
CI:

- `UpdateWhosePredicateStillMatchesAffectsEachRowExactlyOnce`
- `UpdateThatGrowsEveryRowStillAffectsEachRowExactlyOnce`
- `DeleteWhileScanningVisitsEveryRowExactlyOnce`
- `InsertIntoTheTableBeingScannedDoesNotFeedTheScanItsOwnOutput`

For the underlying slot-reuse behaviour these depend on, see
[`TableHeapTest.DeletedSlotIsReusedByNextInsert`](/tests/access_method/table_heap_test.cpp).

## Re-initialization

`init()` rewinds. For a scan that means a fresh `TableHeap::begin()`; for a filter
or projection it means re-initializing the child; for a DML executor it means
re-draining the child and clearing the "already emitted" flag.

A DML executor therefore **re-applies its work** on a second `init()`. That is
pinned rather than left undefined: in practice the child sees no matching rows the
second time, so a re-run of `DELETE FROM users` reports `0` rather than failing.
Anyone stacking a DML executor under something that rewinds should know this.

Rewind is not decoration — it is the contract a future nested-loop join's inner
side would depend on.

## Running a whole plan

```cpp
class ExecutionEngine {
public:
    explicit ExecutionEngine(ExecutionContext* context);
    storage::Result<std::vector<access_method::Row>> execute(const AbstractPlanNode* plan);
};
```

Build the executor tree, `init()` it, drain it. For a `SELECT` the result is the
query's rows; for DML it is the single count row — not special-cased, which is
exactly the payoff of having the writers emit one.

Callers that need RIDs, or want to stop early, should drive a tree from
`buildExecutor()` directly instead.

## Error handling

| Error Code | Condition |
|---|---|
| `ExecutorNotInitialized` | `next()` called before a successful `init()`. |
| `TableNotFound` | The plan's table is not registered in the catalog. |
| `DuplicateTable` | A `CreateTable` names a table that already exists. |
| `CatalogCorrupted` | A scanned table's header-page schema disagrees with the catalog's. |
| `TableCorrupted` | A scanned table's header page failed magic/version validation (see [heap.md](../access_method/heap.md)). |
| `TypeMismatch` | A filter predicate did not evaluate to `BOOLEAN`, or a value could not be coerced to its column's type (see [expressions.md](expressions.md#error-handling)). |
| `InvalidRow` | An inserted or updated row's value count or types do not match the table's schema. |
| `RecordTooLarge` | A `CHAR`/`VARCHAR` value exceeds its column's declared length. |
| `RecordNotFound` | An update or delete target RID stopped being live between the read and write phases. |
| `BufferPoolFull` | Every frame is pinned; see [buffer-pool-manager.md](../storage/buffer-pool-manager.md). |

All fallible operations return a `storage::Result<T>`; nothing throws.

## Concurrency caveat

An executor pipeline is single-threaded and takes no table-level locks. Two
concurrent pipelines over the same table can interleave arbitrarily: a scan can
observe rows a concurrent insert is still appending, and a delete's frozen RID list
can go stale, surfacing as `RecordNotFound`.

There is no rollback. A DML pipeline that fails halfway leaves its completed writes
in place, and `TableHeap::updateRow`'s relocating path is itself non-atomic — it
inserts the new version before tombstoning the old, so an interrupted update leaves
a duplicate rather than a lost row.

The buffer pool's page latches make individual page reads and writes safe, but
nothing above them is atomic. As with the catalog, this matches the engine's
existing single-writer assumption rather than introducing a new gap: nothing above
the heap access method has transactions yet.

One constraint is stricter than "no locking," though, and is easy to violate by
accident: **only one `ExecutionContext` may exist per database at a time**, because
two of them would each open their own `TableHeap` per table. See
[ExecutionContext](#executioncontext).

## Scope and future work

- No limit or distinct. Sort is external merge sort; its memory budget is a tuple count, not bytes.
- No index scan; every access path is a full table scan.
- No `INSERT ... ON CONFLICT`, no `RETURNING`.
- Row-at-a-time only — no vectorization or batching.
- No memory budget on the DML buffer; a `DELETE` matching ten million rows will
  hold ten million RIDs.
- No statement-level rollback.
