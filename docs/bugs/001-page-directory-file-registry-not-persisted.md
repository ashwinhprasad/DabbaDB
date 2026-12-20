# BUG-001: `ArrayPageDirectory`'s file-name registry is never persisted

Status: **fixed** (2026-09-12) · Severity: **critical (data loss)** · Component:
`storage_page_directory` ·
Source: [array_page_directory.cpp](/src/storage/page_directory/src/array_page_directory.cpp),
[array_page_directory.h](/src/storage/page_directory/include/storage/page_directory/array_page_directory.h)
· Found: 2026-09-01, while adding the execution layer

## Resolution

Fixed via route 1 from [Suggested fix](#suggested-fix): a file-name table,
`data_dir/file_registry.dbb`, durably maps each `FileId` to the name it was
registered with and to how many pages have been appended to it so far.
`ArrayPageDirectory::open()` replays it to rebuild `file_registry_` and
`file_id_to_name_` on every open, and derives `next_file_id_` from the
registry's own record count instead of a separately-persisted counter —
closing Defect 2 by construction, since there is now exactly one durable
counter for file ids. See [docs/storage/page-directory.md](../storage/page-directory.md#on-disk-file-registry-file_registrydbb)
for the on-disk format and the crash-safety ordering, and
`tests/storage/page_directory_test.cpp` (`NamedFileRegistrySurvivesReopen`,
`FileIdsAreNotReusedAfterReopen`, `PersistsAcrossReopen`) for the regression
coverage the original report called for.

As part of the same change, the anonymous (un-named) `allocate()` path — which
predated `allocateInFile()` and was already redundant with it — was removed
from `PageDirectory`/`ArrayPageDirectory`/`BufferPoolManager` entirely, so
every page now belongs to a named file and there is only one allocation path
to reason about. `tests/execution/executor_test.cpp`'s `recycleBufferPool()`
now performs a genuine restart (rebuilding `ArrayPageDirectory` and
`DiskManager`, not just `BufferPoolManager`) instead of the documented
workaround below, which is no longer needed.

The analysis below is kept as-written for historical context; it describes the
bug as originally found, before the fix.

## Summary

`ArrayPageDirectory` maps a `LogicalPageId` to a `(file, physical page)` pair. For
pages allocated into a *named* file — which is every table, since
`TableHeap::create` always passes a `file_name` — the file's name lives only in
two in-memory maps, `file_registry_` and `file_id_to_name_`. Neither is written to
`directory.dbb`, and `loadOrInitialiseHeader()` never repopulates them.

The consequence is that **a DabbaDB database cannot be reopened.** Once the
`ArrayPageDirectory` object is destroyed, every named file becomes unreachable,
and the very next thing a new process would do — `SystemCatalog::open()` — fails.
There is no way to recover the data through the public API.

## Impact

1. **Nothing survives a process restart.** All user tables and both catalog tables
   (`dabbadb_tables`, `dabbadb_columns`) live in named files. After a reopen, `resolve()`
   returns the wrong path for all of them.
2. **A reopen followed by any `allocateInFile()` silently corrupts existing
   tables.** See [Defect 2](#defect-2-next_file_id_-is-not-persisted-either)
   below; this is the more dangerous half, because it fails silently rather than
   loudly.
3. The database is effectively in-memory-only today, despite the storage engine
   below it being fully durable. `DiskManager::writePage` flushes on every call
   and the data is sitting correctly on disk — it just cannot be addressed.

## Reproduction

Any sequence that destroys and reopens the `ArrayPageDirectory` over the same
data directory:

```cpp
DiskManager dm;
{
    auto directory = ArrayPageDirectory::open(dm, data_dir).take();
    BufferPoolManager bpm(16, dm, *directory, NO_FLUSHER);

    auto catalog = SystemCatalog::bootstrap(bpm, *directory).take();
    auto heap    = TableHeap::create(bpm, usersSchema(), "table_users").take();
    catalog.registerTable("users", "table_users", heap.tableId(), usersSchema());

    bpm.flushAll();
}   // directory destroyed -- file_registry_ and file_id_to_name_ die with it

auto directory = ArrayPageDirectory::open(dm, data_dir).take();
BufferPoolManager bpm(16, dm, *directory, NO_FLUSHER);
auto catalog = SystemCatalog::open(bpm);   // <-- fails
```

Observed failure:

```
Page 0 is out of bounds in file '/tmp/dabbadb_execution_tests/1.dbb' (file size: 0, required offset: 0)
```

with the data plainly present on disk and untouched:

```
-rw-r--r-- 1 root root     0 1.dbb            <- created empty by the failed read
-rw-r--r-- 1 root root  8192 directory.dbb
-rw-r--r-- 1 root root 16384 system.dbb       <- the catalog, intact and unreachable
-rw-r--r-- 1 root root  8192 table_users.dbb  <- the user table, ditto
```

`1.dbb` is the giveaway: the directory fell back to the numeric naming convention
for a file that was created with a name.

## Root cause

### Defect 1: the name mapping is in-memory only

The two registries are plain members with no on-disk counterpart:

```cpp
// array_page_directory.h
std::unordered_map<std::string, std::pair<FileId, PageId>> file_registry_;
std::unordered_map<FileId, std::string>                    file_id_to_name_;
FileId next_file_id_ = FIRST_DATA_FILE_ID;
```

`allocateInFile()` populates them:

```cpp
// array_page_directory.cpp, allocateInFile()
file_id       = next_file_id_;
next_file_id_ = file_id + 1;
file_id_to_name_[file_id] = file_name;          // in-memory only
...
file_registry_[file_name] = {file_id, physical_page_id + 1};   // in-memory only
```

A directory entry on disk stores only `(file_id, physical_page_id)` — the *name*
that `file_id` stood for is nowhere in the file format. So `resolve()` has to
guess, and its fallback is the numeric convention:

```cpp
// array_page_directory.cpp, resolve()
auto name_it = file_id_to_name_.find(file_id);
if (name_it != file_id_to_name_.end()) {
    file_path = data_dir_ / (name_it->second + DATA_FILE_EXTENSION);
} else {
    file_path = pathForFile(file_id);   // data_dir_ / "<file_id>.dbb"
}
```

On a reopened directory the map is empty, so *every* lookup takes the `else`
branch. Logical page 0 belonged to `system.dbb` (file id 1); it now resolves to
`1.dbb`.

`loadOrInitialiseHeader()` restores `next_logical_page_id_`, `current_file_id_`,
`current_file_next_page_` and `max_pages_per_file_` from the header — but not the
registries, because there is nothing on disk to restore them from.

Note that pages allocated through the *anonymous* `allocate()` overload are
unaffected: they genuinely do live at `<file_id>.dbb`, and `current_file_id_` is
persisted. The bug is specific to `allocateInFile()`, which is what every table
uses.

### Defect 2: `next_file_id_` is not persisted either

This is the quieter and more damaging half. `next_file_id_` resets to
`FIRST_DATA_FILE_ID` (1) on every open, so file ids are **reused across
sessions**:

| Session | Call | Assigned `FileId` | Backing file |
|---|---|---|---|
| 1 | `allocateInFile("system")` | 1 | `system.dbb` |
| 1 | `allocateInFile("table_users")` | 2 | `table_users.dbb` |
| 2 (after reopen) | `allocateInFile("table_orders")` | **1** | `table_orders.dbb` |

Directory entries are permanent. After session 2, the entries written in session 1
for `system` still say `file_id == 1` — but `file_id 1` now means
`table_orders.dbb`. Reads for the catalog would be served pages from an unrelated
table, and writes would scribble over it. Unlike Defect 1, this produces no error;
it returns plausible wrong data.

There are also two independent counters over one `FileId` space —
`current_file_id_` (advanced by `allocate()`, persisted) and `next_file_id_`
(advanced by `allocateInFile()`, not persisted) — so the two allocation paths can
collide even within a single session once enough files exist.

## Why the test suite did not catch it

`SystemCatalog::open()` is exercised in
[system_catalog_test.cpp](/tests/catalog/system_catalog_test.cpp), but only
against a **live** `ArrayPageDirectory` instance — the test rebuilds the catalog
object, not the directory. Every fixture in the suite creates its directory in
`SetUp()` and destroys it in `TearDown()`, so no test has ever reopened one over
populated data.

[`ArrayPageDirectoryTest`](/tests/storage/page_directory_test.cpp) does test
reopen, but through `allocate()` (the anonymous path), which works correctly.

The gap is precise: **no test reopens a directory that has named files in it.**

## Suggested fix

The registries need an on-disk home. Sketches, roughly in order of preference:

1. **A file-name table inside `directory.dbb`.** Reserve one or more pages after
   the header for `(file_id, name)` records, append to it in `allocateInFile()`,
   and replay it in `loadOrInitialiseHeader()`. This also lets `next_file_id_` be
   derived as `max(file_id) + 1` on load rather than persisted separately, which
   removes the two-counter problem by construction.
   - Requires bumping `DIRECTORY_FORMAT_VERSION`; the reserved header bytes at
     offsets 40/44/48 are available for a "file table page count" field.
   - `MAX_COLUMN_NAME_LENGTH`-style fixed-width name records keep replay simple.
2. **Persist `next_file_id_` in the header and reconstruct names by scanning the
   data directory.** Cheaper, but it makes the on-disk filename authoritative,
   which breaks if a file is renamed and cannot distinguish a file id from a
   coincidentally-numeric table name.
3. **Drop `FileId` indirection for named files** and store the name directly in
   each directory entry. Simplest conceptually, but it inflates the entry from 8
   bytes to 8 + name width, which shrinks `ENTRIES_PER_DIRECTORY_PAGE`
   considerably and changes the entry geometry the header validates.

Whichever route: unify the two allocation paths onto a single `FileId` counter,
and add a regression test that reopens an `ArrayPageDirectory` over a database
containing named files.

## Current workaround

None at the storage layer — the data is genuinely unaddressable once the directory
object is gone.

The execution suite works around it in
[executor_test.cpp](/tests/execution/executor_test.cpp): its
`recycleBufferPool()` helper flushes and rebuilds the `BufferPoolManager` and the
`SystemCatalog` while deliberately keeping the `ArrayPageDirectory` instance
alive. That still proves executor writes reach disk rather than living in a frame
— a cold buffer pool must read every page back — but it is a weaker assertion than
a true restart, and the helper carries a comment saying so. Those three tests
(`InsertedRowsSurviveAColdBufferPool` and friends) should be upgraded to a real
reopen once this is fixed.

## Related

- [docs/storage/page-directory.md](../storage/page-directory.md) — the directory's
  on-disk format and durability notes.
- [docs/index.md](../index.md) — listed under *Not yet implemented*.
