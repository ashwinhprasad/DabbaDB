# PageDirectory

Module: `storage_page_directory` · Headers: [storage/page_directory/page_directory.h](/src/storage/page_directory/include/storage/page_directory/page_directory.h), [storage/page_directory/array_page_directory.h](/src/storage/page_directory/include/storage/page_directory/array_page_directory.h) · Depends on: `storage_common`, `storage_disk`

## Why a directory exists

Everything above this layer (the buffer pool, and eventually access methods)
addresses pages by a **logical page id** — a location-independent, permanent
name for a page. A `PageDirectory` is what translates a logical id into a
**physical location**: which file, and which page number within it.

```
   logical id space                        physical files on disk
  ┌──────────────────┐                    ┌─────────────────────────────┐
  │ 0                │── resolve() ──────▶│ data_dir/table_users.dbb p7 │
  │ 1                │── resolve() ──────▶│ data_dir/table_users.dbb p3 │
  │ 2                │── resolve() ──────▶│ data_dir/system.dbb      p0 │
  │ ...              │                    │ ...                          │
  └──────────────────┘                    └─────────────────────────────┘
```

`PageDirectory` (in `page_directory.h`) is an abstract interface with three
operations:

| Method | Purpose |
|---|---|
| `allocateInFile(name)` | Reserve the next logical id and durably record a backing location for it inside the named file (creating the file's registry entry the first time `name` is seen). Returns the id **and** the location, so callers never immediately `resolve()` what they just allocated. |
| `resolve(id)` | Translate a logical id to its `{file_path, page_id}`. |
| `flush()` | Make all pending mapping state durable. |
| `pageCount()` | Exclusive upper bound on logical ids ever handed out (no I/O; `const`). |

Being an interface means the mapping strategy can be swapped later (e.g. for a
B+tree-indexed directory) without touching any caller.

Every page belongs to a named file — there is no anonymous/numeric allocation
path. `TableHeap::create` and `SystemCatalog::bootstrap` always pass a
`file_name` (e.g. `"table_users"`, `"system"`), and `allocateInFile` derives
the on-disk file name directly from it (`data_dir/<name>.dbb`).

## `ArrayPageDirectory`

The current (and only) implementation: a flat array of `{file_id,
physical_page_id}` entries, indexed directly by logical page id, stored on
disk in `data_dir/directory.dbb`. A second file, `data_dir/file_registry.dbb`,
durably maps each `file_id` back to the name it was created with — see
[On-disk file registry](#on-disk-file-registry-file_registrydbb) below.

### On-disk layout

```
data_dir/directory.dbb
┌─────────────┬─────────────┬─────────────┬─────────────┐
│  header      │ entry page 0 │ entry page 1 │ entry page 2 │ ...
│ (page 0)     │ (page 1)     │ (page 2)     │ (page 3)     │
└─────────────┴─────────────┴─────────────┴─────────────┘
                logical ids     logical ids     logical ids
                  0..511          512..1023      1024..1535

one entry (8 bytes):
┌───────────────────────┬───────────────────────┐
│ file_id (uint32)       │ physical_page_id (uint32)│
└───────────────────────┴───────────────────────┘
 offset +0                offset +4

512 entries exactly tile one 4096-byte page (4096 / 8 = 512).
```

`file_id == 0` is reserved (`INVALID_FILE_ID`) and never handed out, which is
what makes an all-zero entry — exactly what an unwritten region of the file
reads back as — unambiguously mean "not yet allocated". `directory.dbb` itself
never stores the *name* behind a `file_id`; that lives in `file_registry.dbb`.

### Header (page 0)

```
offset  0   8      12      16       20                  24                 28-35        36
        ┌───┬──────┬───────┬────────┬───────────────────┬──────────────────┬────────────┬───────────────────────┬─────┐
        │magic(u64)│version│page_sz │entry_sz│entries/pg│next_logical_page │reserved (0)│max_pages_per_file     │ reserved (0) │
        └───┴──────┴───────┴────────┴───────────────────┴──────────────────┴────────────┴───────────────────────┴─────┘
```

- **magic** (`0xDABBADB0D1EC7041`) also doubles as an endianness guard: it is a
  palindrome-breaking value whose byte-swap is not equal to itself.
- **version / page_size / entry_size / entries_per_page** are a geometry
  fingerprint — a mismatch on open fails fast with `DirectoryCorrupted` instead
  of silently misreading entries. Version is currently 2; v1 used offsets
  28–35 for a `current_file_id`/`current_file_next_page` pair that belonged to
  an anonymous, un-named allocation path since removed (every page now belongs
  to a named file).
- **max_pages_per_file** is recorded at first creation and read back
  thereafter, so an existing database keeps its original file-capacity
  geometry even if the compiled-in default changes later.
- next_file_id is deliberately **not** stored here — see
  [On-disk file registry](#on-disk-file-registry-file_registrydbb).

### Allocation

`allocateInFile(name)` hands out logical ids monotonically. The first call for
a given `name` mints a new `FileId` and registers it in `file_registry.dbb`;
subsequent calls append to that same file. There is no rollover to a second
physical file once one fills up — `allocateInFile` returns `OutOfSpace` once a
named file reaches `max_pages_per_file`, and it is up to a higher layer to
start a new file if it needs more room than that (not yet implemented; today
`max_pages_per_file` defaults to 2^18 pages = 1 GiB per file, which no table in
this codebase has hit).

The crash-safety rule baked into `allocateInFile()` is **entry before header**,
same as before, plus one more step ahead of it for a never-before-seen name —
**registry record before registry header before directory entry before
directory header**:

```
   allocateInFile(name), name never seen before:
       1. write file_registry.dbb's record {name, next_page=1}   ── durable FIRST
       2. write file_registry.dbb's header count += 1             ── durable SECOND
       3. write directory.dbb's entry for the new logical id       ── durable THIRD
       4. write directory.dbb's header next_logical_page += 1      ── durable FOURTH

   allocateInFile(name), name already registered:
       1. write file_registry.dbb's record {name, next_page += 1} ── durable FIRST
       2. write directory.dbb's entry for the new logical id       ── durable SECOND
       3. write directory.dbb's header next_logical_page += 1      ── durable THIRD
```

Every step only ever advertises a *reservation* one step ahead of what is
actually referenced. A crash between any two steps leaves, at worst, an
orphaned or skipped slot — a wasted page or a file id nobody will ever see
again — never two logical ids aliasing one physical location, and never a
directory entry that names a file the registry doesn't know about.

### On-disk file registry (`file_registry.dbb`)

This is what makes reopening a database with named tables actually work
([BUG-001](/docs/bugs/001-page-directory-file-registry-not-persisted.md)):
`directory.dbb`'s entries only ever store a numeric `file_id`; the name that
`file_id` stands for is durable here instead, so `open()` can rebuild
`file_id_to_name_` / `file_registry_` from disk rather than starting them
empty.

```
data_dir/file_registry.dbb
┌─────────────┬──────────────┬──────────────┐
│  header      │ record for   │ record for   │ ...
│ (page 0)     │ file_id 1    │ file_id 2    │
└─────────────┴──────────────┴──────────────┘

one record (64 bytes):
┌───────────────────────────────┬───────────────────┐
│ name (char[60], NUL-padded)    │ next_page_in_file  │
└───────────────────────────────┴───────────────────┘
 offset +0                        offset +60

64 records exactly tile one 4096-byte page (4096 / 64 = 64).
```

Records are indexed directly by `file_id - FIRST_DATA_FILE_ID`, the same
flat-array trick the entry table uses for logical ids. Because `FileId`s are
handed out sequentially, the occupied slots are always a contiguous prefix —
which is what lets the header's `count` field double as `next_file_id -
FIRST_DATA_FILE_ID`. There is exactly one durable counter for file ids, not two
that could disagree (the bug's "Defect 2": `next_file_id_` used to reset to 1
on every reopen, silently reusing ids and aliasing whichever file used to hold
that id).

### Read cache

`resolve()` and `allocateInFile()` share an in-memory cache of directory pages
(`cache_: unordered_map<PageId, CachedDirectoryPage>`), and `file_registry.dbb`
has its own equivalent cache (`registry_cache_`) so that repeated appends to
the same named file are hash-map hits, not disk reads. Each is capped at
`DIRECTORY_CACHE_MAX_PAGES` (4096 pages, ~16 MiB); once exceeded, all dirty
pages are flushed and the whole cache is dropped rather than maintaining an
LRU — the directory is cold relative to the buffer pool, so a flush-and-clear
is an adequate (and much simpler) substitute.

### Thread safety

A single `mutex_` guards both caches and all header state. This is
intentionally coarse: `resolve()` is a hash lookup plus two 4-byte reads once
cached, so the main cost is that a **cold** `resolve()` holds the lock across a
disk read, serializing other directory calls for its duration. `BufferPoolManager`
calls into the directory without holding its own latch specifically so this can
never form a lock cycle with the buffer pool (see
[buffer-pool-manager.md](buffer-pool-manager.md#locking-invariant)).

### Durability caveat

Like `DiskManager`, this protects against process crash, not power loss:
`writePage` is never followed by an `fsync`.
