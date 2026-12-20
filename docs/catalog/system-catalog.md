# System Catalog

Module: `catalog` · Header:
[system_catalog.h](/src/catalog/include/catalog/system_catalog.h) · Depends
on: `access_method_heap`, `access_method_schema`, `storage_buffer_pool`,
`storage_page_directory`

`SystemCatalog` answers two questions any client needs answered before it can
touch a table: "what tables exist?" and "what does this table's schema look
like, and where does it live?" It stores that information in two ordinary
heap tables, `dabbadb_tables` and `dabbadb_columns`, both living in one shared backing
file, `"system"` (i.e. `data_dir/system.dbb` — the "location" a fresh database
always reserves for its own bookkeeping).

## The bootstrap problem

A `TableHeap`'s identity is the `LogicalPageId` of its header page (see
[heap.md](../access_method/heap.md#header-page-layout)). Normally the catalog
is exactly the thing that remembers that id for you — but that begs the
question of how you find *the catalog's own* two tables, since there is
nothing above the catalog to remember it for you.

The fix used here is the same one real databases use for their bootstrap
catalogs (e.g. Postgres reserving low, fixed OIDs for its core catalog tables and
friends): `dabbadb_tables` and `dabbadb_columns` are required to be the first two
tables ever created against a fresh `PageDirectory`. Since `TableHeap::create`
allocates exactly two logical pages (a header page, then one data page) via
`BufferPoolManager::newPage`, and a brand-new `PageDirectory` hands out
logical ids monotonically starting at 0, that pins them to fixed, compile-time
constants:

```
logical id:     0            1            2            3
               ┌────────────┬────────────┬────────────┬────────────┐
               │ dabbadb_tables   │ dabbadb_tables   │ dabbadb_columns  │ dabbadb_columns  │
               │ header page │ data page 0 │ header page │ data page 0 │
               └────────────┴────────────┴────────────┴────────────┘
```

`SystemCatalog::bootstrap(bpm, page_directory)`:

1. Fails with `CatalogCorrupted` unless `page_directory.pageCount() == 0` —
   i.e. unless this is a genuinely fresh database and bootstrap is the very
   first thing done to it.
2. Creates `dabbadb_tables`, then defensively verifies its `tableId()` is `0`.
3. Creates `dabbadb_columns`, then defensively verifies its `tableId()` is `2`.

Both checks return `CatalogCorrupted` on failure — they should never actually
trip given the `pageCount() == 0` precondition, but they turn a silent
wrong-answer bug into a loud one if that invariant is ever violated.

`SystemCatalog::open(bpm)` reopens an existing database's catalog by calling
`TableHeap::open` against those same two fixed ids. No other bootstrap state
is needed.

## `dabbadb_tables`

| Column | Type | Meaning |
|---|---|---|
| `table_id` | `INT64` | The registered table's `TableHeap::tableId()` (a `LogicalPageId`, widened to `int64_t` since `Row`/`Value` has no unsigned integer type). |
| `table_name` | `VARCHAR(63)` | The table's name, as passed to `registerTable`. |
| `file_name` | `VARCHAR(63)` | The backing file name to pass to `TableHeap::open` (see [heap.md](../access_method/heap.md)). |

## `dabbadb_columns`

One row per column of every registered table, in declaration order:

| Column | Type | Meaning |
|---|---|---|
| `table_id` | `INT64` | Foreign key into `dabbadb_tables.table_id`. |
| `column_name` | `VARCHAR(63)` | The column's name. |
| `column_type` | `INT32` | `access_method::ColumnType` enum value, widened to `int32_t`. |
| `column_length` | `INT32` | `Column::length` (CHAR/VARCHAR width, 0 otherwise), widened to `int32_t`. |
| `ordinal_position` | `INT32` | 0-based position in the table's schema. Stored explicitly so `getTableInfo()` can reconstruct declaration order without depending on heap scan/insertion order. |

Neither `VARCHAR(63)` bound is tied to
[`MAX_COLUMN_NAME_LENGTH`](../access_method/schema.md) (31 chars) — that limit
is about fitting a column name into a table header page's fixed-width slot.
Catalog names are ordinary row values with no such constraint; 63 is just a
generous identifier cap.

## API

```cpp
class SystemCatalog {
public:
    static storage::Result<SystemCatalog> bootstrap(storage::BufferPoolManager&    bpm,
                                                      const storage::PageDirectory& page_directory);
    static storage::Result<SystemCatalog> open(storage::BufferPoolManager& bpm);

    storage::Result<void> registerTable(const std::string&           table_name,
                                         const std::string&           file_name,
                                         storage::LogicalPageId        table_id,
                                         const access_method::Schema& schema);

    storage::Result<std::vector<std::string>> listTables();
    storage::Result<TableInfo>                getTableInfo(const std::string& table_name);
};
```

`SystemCatalog` is **registration-only**: it never creates a `TableHeap`
itself. The caller creates the table exactly as before
(`TableHeap::create(bpm, schema, file_name)`), then registers it:

```cpp
auto heap_result = TableHeap::create(bpm, schema, "table_users");
TableHeap heap = heap_result.take();

auto register_result = catalog.registerTable("users", "table_users", heap.tableId(), schema);
```

### `registerTable()`

1. Scans `dabbadb_tables` for an existing row with the same `table_name`; fails
   with `DuplicateTable` if found.
2. Inserts one row into `dabbadb_tables`.
3. Inserts one row per schema column into `dabbadb_columns`, tagged with its
   `ordinal_position`.

### `listTables()`

A `TableIterator` scan over `dabbadb_tables`, collecting `table_name` values.

### `getTableInfo()`

1. Scans `dabbadb_tables` for the matching `table_name`; fails with
   `TableNotFound` if absent.
2. Scans `dabbadb_columns`, filtering by `table_id`, and sorts the matches by
   `ordinal_position` to rebuild the schema's declared column order.
3. Returns a `TableInfo`:

```cpp
struct ColumnInfo {
    std::string               name;
    access_method::ColumnType type;
    uint32_t                  length;
};

struct TableInfo {
    storage::LogicalPageId  table_id;
    std::string             table_name;
    std::string             file_name;   // pass straight to TableHeap::open
    std::vector<ColumnInfo> columns;     // sorted by ordinal position
};
```

To actually use the table, reopen it with the returned location:

```cpp
auto info = catalog.getTableInfo("users").take();
auto heap = TableHeap::open(bpm, info.table_id, info.file_name).take();
```

## Error handling

| Error Code | Condition |
|---|---|
| `CatalogCorrupted` | `bootstrap()` called on a non-empty `PageDirectory`, or a system table didn't land on its reserved header page id. |
| `DuplicateTable` | `registerTable()` called with a `table_name` that already exists in `dabbadb_tables`. |
| `TableNotFound` | `getTableInfo()` called with a `table_name` that isn't registered. |

All fallible operations return a `storage::Result<T>`; nothing throws.

## Concurrency caveat

`registerTable()`'s duplicate-name check and its two-table insert are not
atomic: two concurrent `registerTable("same_name", ...)` calls can both pass
the check before either inserts, and a failure between the `dabbadb_tables` insert
and the `dabbadb_columns` inserts leaves a table registered with an incomplete
column list. Nothing above the heap access method has transactions yet (see
[heap.md](../access_method/heap.md)), so this matches the rest of the engine's
current single-writer assumption rather than being a new gap.
