# Catalog

The catalog sits above the access methods and gives every other table a
name. Without it, a table's only identity is the `LogicalPageId` of its
header page — fine for tests, useless for a real client that wants to say
"give me the `users` table."

```
                      ┌──────────────────────────┐
                      │        catalog            │   SystemCatalog
                      │  (name -> table lookup)   │   dabbadb_tables, dabbadb_columns
                      └────────────┬─────────────┘
                                   │ TableHeap::create / open, insertRow, TableIterator
                                   ▼
                      ┌──────────────────────────┐
                      │   access_method_heap      │   TableHeap, TableIterator
                      │   access_method_schema    │   Schema, Row DTOs
                      └────────────┬─────────────┘
                                   │
                                  ...
```

`SystemCatalog` is not a new storage layer — it is an ordinary client of the
heap access method, exactly like a future SQL executor would be. It stores its
own metadata in two heap tables (`dabbadb_tables`, `dabbadb_columns`), the same way any
other table would be stored.

## Module layout

```
src/catalog/
├── CMakeLists.txt          # `catalog` target
├── include/catalog/
│   └── system_catalog.h    # SystemCatalog, TableInfo, ColumnInfo
└── src/
    └── system_catalog.cpp
```

`catalog` depends on `access_method_heap`, `access_method_schema`,
`storage_buffer_pool`, and `storage_page_directory` (the last one only for
`PageDirectory::pageCount()`, used by the bootstrap invariant check — see
below).

## Detailed documentation

See [system-catalog.md](system-catalog.md) for the on-disk schema of
`dabbadb_tables`/`dabbadb_columns`, the bootstrap invariant, and the full API walkthrough.

## Scope and future work

**What's implemented now:**

- Table + column metadata only (`registerTable`, `listTables`, `getTableInfo`).
- Bootstrap via fixed, well-known header page ids for the two system tables.

**Explicitly out of scope (future work):**

- `DropTable` / metadata mutation after registration.
- Indexes, views, or any catalog object besides tables and columns.
- Concurrent-safe `registerTable` (no locking; see
  [system-catalog.md](system-catalog.md#concurrency-caveat)).
