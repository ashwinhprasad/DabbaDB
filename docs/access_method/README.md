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

- Fixed-size column types only: INT32, INT64, DOUBLE, BOOLEAN, CHAR(N).
- Heap (unordered) storage with slotted pages.
- Insert, get, delete (tombstone only; no update, no compaction).
- Full-table scans via `TableIterator`; filtering is caller's responsibility.
- No table catalog yet — a table's identity is the `LogicalPageId` of its header
  page, which callers (tests, and eventually a real catalog) are responsible for
  persisting.

**Explicitly out of scope (future work):**

- Variable-length columns (VARCHAR, BLOB).
- Table catalog (name → table id mapping).
- UPDATE support.
- Page compaction / defragmentation.
- Secondary indexes.
- B+tree access method.
