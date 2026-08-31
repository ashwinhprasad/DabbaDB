# DabbaDB Documentation

DabbaDB is a toy SQL database built from the ground up as a learning project. It
is organized as a stack of independent layers, each with its own detailed
documentation.

## Table of Contents

### Getting Started

- [Installation](installation.md) — building from source inside a Docker dev
  container
- [Running Tests](running-tests.md) — using `ctest` and individual test binaries

### Architecture

- [Architecture Overview](architecture.md) — the full stack diagram, module
  layout, and dependency rules

### Storage Engine

The bottom of the stack: everything an access method needs to read/write pages.

- **[Storage Engine Overview](storage/README.md)** — how the layers fit together
- [Page & Result](storage/common.md) — `Page`, `Result<T>`, `Error`
- [DiskManager](storage/disk-manager.md) — raw file I/O, page-level reads/writes
- [PageDirectory](storage/page-directory.md) — logical → physical page mapping,
  `ArrayPageDirectory` implementation
- [BufferPoolManager](storage/buffer-pool-manager.md) — in-memory page cache,
  clock replacement, background flushing
- [Page Guards](storage/page-guard.md) — RAII latch/pin ownership
  (`ReadPageGuard`, `WritePageGuard`)

### Access Methods

Table-level storage: schemas, rows, and the heap (slotted-page) organization.

- **[Access Methods Overview](access_method/README.md)** — what's implemented,
  what's planned
- [Schema & Row](access_method/schema.md) — column types (`INT32`, `INT64`,
  `DOUBLE`, `BOOLEAN`, `CHAR(N)`), schema validation, row (de)serialization
- [Heap Access Method](access_method/heap.md) — slotted-page layout, `RID`,
  `TableHeap`, `TableIterator`, header page structure

### Catalog

Name → table lookup, sitting above the access methods.

- **[Catalog Overview](catalog/README.md)** — how the catalog reuses the heap
  access method for its own bookkeeping
- [System Catalog](catalog/system-catalog.md) — `pg_tables`/`pg_columns`
  schemas, the bootstrap invariant, `registerTable`/`listTables`/`getTableInfo`

## Quick Reference

### Key Abstractions

| Layer | Abstraction | What it does |
|---|---|---|
| Storage | `Page` | 4096-byte buffer; fundamental unit of I/O |
| Storage | `LogicalPageId` | Location-independent page name |
| Storage | `DiskManager` | Reads/writes pages from files |
| Storage | `PageDirectory` | Maps logical → `(file, physical page)` |
| Storage | `BufferPoolManager` | In-memory page cache, eviction, flushing |
| Storage | `ReadPageGuard` / `WritePageGuard` | RAII pin + latch |
| Access Method | `Schema` | Table column layout (names, types, offsets) |
| Access Method | `Row` | One row's typed values (serialize/deserialize) |
| Access Method | `RID` | `{page_id, slot_num}` — one row's address |
| Access Method | `TableHeap` | Unordered table (slotted pages) |
| Access Method | `TableIterator` | Forward cursor over live rows |
| Catalog | `SystemCatalog` | Table/column metadata: `registerTable`, `listTables`, `getTableInfo` |

### Common Patterns

**Creating a table:**

```cpp
auto schema_result = Schema::create({
    Column{"id", ColumnType::INT32, 0},
    Column{"name", ColumnType::CHAR, 32},
});
auto heap_result = TableHeap::create(bpm, schema_result.take(), "table_users");
TableHeap heap = heap_result.take();
LogicalPageId table_id = heap.tableId();

// Make it discoverable by name (see docs/catalog/system-catalog.md):
catalog.registerTable("users", "table_users", table_id, heap.schema());
```

**Inserting a row:**

```cpp
Row row({int32_t{42}, std::string{"alice"}});
auto rid_result = heap.insertRow(row);
RID rid = rid_result.take();
```

**Reading a row:**

```cpp
auto row_result = heap.getRow(rid);
Row row = row_result.take();
int32_t id = std::get<int32_t>(row.get(0));
```

**Scanning with a filter:**

```cpp
for (auto it = heap.begin(); it.isValid(); it.next()) {
    auto row_result = it.row();
    const Row& row = row_result.value();
    if (std::get<int32_t>(row.get(0)) > 100) {
        // process matching row
    }
}
```

## Status and Future Work

**What's working:**

- Complete storage engine: disk I/O, logical page directory, buffer pool with
  clock replacement.
- Heap access method: fixed-size rows, insert/get/delete (tombstone only),
  full-table scans.
- System catalog: table/column metadata (`registerTable`, `listTables`,
  `getTableInfo`), bootstrapped via fixed well-known header page ids.
- Comprehensive test suite (84 tests as of this writing).

**Not yet implemented:**

- Variable-length columns (VARCHAR, BLOB).
- UPDATE support (only insert/delete).
- Page compaction / defragmentation (not needed for fixed-size rows).
- Secondary indexes.
- B+tree access method.
- Query execution (parser, planner, executor).
- Transactions, concurrency control, WAL.
- Network protocol / client drivers.

## Contributing

This is a learning project, but clean pull requests that follow the existing
code style and documentation conventions are welcome. Every new feature or fix
should include:

- Tests in `tests/` (using GoogleTest).
- Documentation in `docs/` (matching the style of existing `.md` files).
- An update to this index if a new doc file is added.
