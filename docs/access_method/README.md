# Access Methods

Access methods sit above the storage engine and provide table-level abstractions
for storing and retrieving rows. The heap (unordered, slotted-page) access
method is currently the only one implemented.

```
                      ┌──────────────────────────┐
                      │   Access Methods         │   TableHeap, B+tree (future)
                      │   (table-level storage)  │   Row DTOs, Schema
                      └────────────┬─────────────┘
                                   │ fetchRead / fetchWrite / newPage
                                   ▼
                      ┌──────────────────────────┐
                      │     storage_buffer_pool   │   BufferPoolManager
                      │  (clock-replacement cache) │   ReadPageGuard / WritePageGuard
                      └────────────┬─────────────┘
                                   │
                                  ...
```

## Module layout

The access method layer is split into two submodules under
[src/access_method](/src/access_method):

```
src/access_method/
├── CMakeLists.txt          # aggregates schema + heap into `access_method` target
├── schema/                 # access_method_schema — Column, Schema, Row
│   ├── CMakeLists.txt
│   ├── include/access_method/schema/
│   │   ├── column.h
│   │   ├── schema.h
│   │   └── row.h
│   └── src/
│       ├── schema.cpp
│       └── row.cpp
└── heap/                   # access_method_heap — RID, heap_page, TableHeap, TableIterator
    ├── CMakeLists.txt
    ├── include/access_method/heap/
    │   ├── rid.h
    │   ├── heap_page.h
    │   ├── table_heap.h
    │   └── table_iterator.h
    └── src/
        ├── heap_page.cpp
        ├── table_heap.cpp
        └── table_iterator.cpp
```

`access_method_schema` depends only on `storage_common` (for `Result<T>` /
`Error`), and `access_method_heap` depends on `access_method_schema` and
`storage_buffer_pool`.

## Detailed documentation

See the per-module deep dives below:

- [Schema & Row](schema.md) — column types, schema validation, row
  (de)serialization
- [Heap access method](heap.md) — RID, slotted-page layout, TableHeap,
  TableIterator

## Scope and future work

**What's implemented now:**

- Column types INT32, INT64, DOUBLE, BOOLEAN, CHAR(N) and VARCHAR(N).
- Heap (unordered) storage with slotted pages.
- Insert, get, update, delete (delete is a tombstone only; no compaction).
- Full-table scans via `TableIterator`; filtering is caller's responsibility —
  the canonical caller is now
  [`execution::FilterExecutor`](../execution/executors.md).
- Name → table lookup lives one layer up, in
  [`catalog::SystemCatalog`](../catalog/system-catalog.md) — `TableHeap`'s own
  identity is just the `LogicalPageId` of its header page.

**Explicitly out of scope (future work):**

- BLOB / large-object columns.
- Page compaction / defragmentation. An in-place update that shrinks a record
  forfeits the difference until the slot is reused.
- Secondary indexes.
- B+tree access method.
