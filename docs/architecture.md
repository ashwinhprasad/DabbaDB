# Architecture

DabbaDB is built as a stack of independent layers. Each layer knows only about
the layer directly below it, and exposes an abstract interface where a future
alternative implementation is expected (e.g. the page directory).

`execution` is the one deliberate exception: it reaches past the catalog to the
heap access method as well. The catalog is a *registration* service — it records
that a table exists and what shape it has, but never hands back an open
`TableHeap` — so a query engine has to talk to both.

```
                      ┌──────────────────────────┐
                      │        execution          │   plan nodes, expressions,
                      │  (Volcano pull pipeline)  │   executors, ExecutionContext
                      └──────┬────────────┬──────┘
        getTableInfo         │            │  TableHeap::open, insertRow,
                             ▼            │  updateRow, deleteRow, TableIterator
                      ┌──────────────────────────┐  │
                      │        catalog            │  │  SystemCatalog (dabbadb_tables, dabbadb_columns)
                      │  (name -> table lookup)   │  │
                      └────────────┬─────────────┘  │
                                   │ TableHeap::create / open, insertRow, TableIterator
                                   ▼            ◀───┘
                      ┌──────────────────────────┐
                      │   access_method_heap      │   TableHeap, TableIterator (slotted pages)
                      │   access_method_schema    │   Schema, Row DTOs
                      └────────────┬─────────────┘
                                   │ fetchRead / fetchWrite / newPage
                                   ▼
                      ┌──────────────────────────┐
                      │     storage_buffer_pool   │   BufferPoolManager
                      │  (clock-replacement cache) │   ReadPageGuard / WritePageGuard
                      └────────────┬─────────────┘
                        resolve() │ │ allocate() / flush()
                                   ▼
                      ┌──────────────────────────┐
                      │  storage_page_directory   │   PageDirectory (interface)
                      │ (logical → physical map)  │   ArrayPageDirectory (impl)
                      └────────────┬─────────────┘
                          readPage │ │ writePage
                                   ▼
                      ┌──────────────────────────┐
                      │      storage_disk         │   DiskManager
                      │   (raw file I/O)          │
                      └────────────┬─────────────┘
                                   │ std::fstream
                                   ▼
                      ┌──────────────────────────┐
                      │      storage_common       │   Page, Result<T>, Error
                      │  (shared value types)     │   (header-only)
                      └──────────────────────────┘
```

## Module layout

Each box above is a separate CMake target, built as its own static library
(`storage_common` and `access_method` are header-only/`INTERFACE` aggregates):

```
src/execution/              # execution — plan nodes, expressions, executors
├── CMakeLists.txt
├── include/execution/
│   ├── expressions/        # AbstractExpression + column/constant/comparison/logic/arithmetic
│   ├── plans/              # AbstractPlanNode + the six node types
│   └── executors/          # AbstractExecutor + the six executors
└── src/

src/catalog/                # catalog — SystemCatalog, TableInfo, ColumnInfo

src/access_method/
├── CMakeLists.txt          # aggregates schema + heap into `access_method`
├── schema/                 # access_method_schema — Column, Schema, Row
└── heap/                   # access_method_heap   — RID, heap_page, TableHeap, TableIterator

src/storage/
├── CMakeLists.txt          # aggregates the submodules into one `storage` target
├── common/                 # storage_common  — Page, Result<T>, Error
├── disk/                   # storage_disk    — DiskManager
├── page_directory/         # storage_page_directory — PageDirectory, ArrayPageDirectory
└── buffer_pool/            # storage_buffer_pool    — BufferPoolManager, page guards
```

Every submodule follows the same shape:

```
<submodule>/
├── CMakeLists.txt          # one static library target
├── include/<namespace>/    # the module's public headers
└── src/                    # its .cpp files, listed explicitly (no globbing)
```

## Dependency rules

- `planner` → `parser`, `catalog` (not `execution`; the future physical planner is
  the first layer to bridge the two)
- `execution` → `catalog`, and `execution` → `access_method_heap` directly
- `access_method_heap` → `access_method_schema` → `storage_common`
- `access_method_heap` → `storage_buffer_pool` → `storage_page_directory` →
  `storage_disk` → `storage_common`
- `catalog` → `access_method_heap` (and `storage_page_directory`, for the
  bootstrap invariant check)

The storage engine has no knowledge of tables or schemas; access methods are the
first layer that understands "a row of typed values."

## Detailed documentation

See [docs/](index.md) for the full documentation index.

**Execution** ([execution/README.md](execution/README.md)):

- [Plan nodes](execution/plan-nodes.md) — the six physical operators,
  output-schema derivation, name-to-index binding
- [Expressions](execution/expressions.md) — column/constant/comparison/logic/
  arithmetic, and the type-promotion rules
- [Executors](execution/executors.md) — the `init()`/`next()` protocol,
  `ExecutionContext`, the Halloween problem

**Catalog** ([catalog/README.md](catalog/README.md)):

- [System catalog](catalog/system-catalog.md) — dabbadb_tables/dabbadb_columns,
  bootstrap invariant, registerTable/listTables/getTableInfo

**Storage engine** ([storage/README.md](storage/README.md)):

- [Page & Result](storage/common.md) — the fundamental value types
- [DiskManager](storage/disk-manager.md) — raw page I/O against the filesystem
- [PageDirectory](storage/page-directory.md) — logical → physical page mapping
- [BufferPoolManager](storage/buffer-pool-manager.md) — the in-memory page cache
- [Page guards](storage/page-guard.md) — RAII latch/pin ownership

**Access methods** ([access_method/README.md](access_method/README.md)):

- [Schema & Row](access_method/schema.md) — column types, schema validation, row
  (de)serialization
- [Heap access method](access_method/heap.md) — RID, slotted-page layout,
  TableHeap, TableIterator
