# PageDirectory

Module: `storage_page_directory` · Headers: [storage/page_directory/page_directory.h](/src/storage/page_directory/include/storage/page_directory/page_directory.h), [storage/page_directory/array_page_directory.h](/src/storage/page_directory/include/storage/page_directory/array_page_directory.h) · Depends on: `storage_common`, `storage_disk`

## Why a directory exists

Everything above this layer (the buffer pool, and eventually access methods)
addresses pages by a **logical page id** — a location-independent, permanent
name for a page. A `PageDirectory` is what translates a logical id into a
**physical location**: which file, and which page number within it.

```
   logical id space                        physical files on disk
  ┌──────────────────┐                    ┌───────────────────────┐
  │ 0                │── resolve() ──────▶│ data_dir/1.dbb  page 7 │
  │ 1                │── resolve() ──────▶│ data_dir/1.dbb  page 3 │
  │ 2                │── resolve() ──────▶│ data_dir/2.dbb  page 0 │
  │ ...              │                    │ ...                    │
  └──────────────────┘                    └───────────────────────┘
```

`PageDirectory` (in `page_directory.h`) is an abstract interface with three
operations:

| Method | Purpose |
|---|---|
| `allocate()` | Reserve the next logical id and durably record a backing location for it. Returns the id **and** the location, so callers never immediately `resolve()` what they just allocated. |
| `resolve(id)` | Translate a logical id to its `{file_path, page_id}`. |
| `flush()` | Make all pending mapping state durable. |
| `pageCount()` | Exclusive upper bound on logical ids ever handed out (no I/O; `const`). |

Being an interface means the mapping strategy can be swapped later (e.g. for a
B+tree-indexed directory) without touching any caller.

## `ArrayPageDirectory`

The current (and only) implementation: a flat array of `{file_id,
physical_page_id}` entries, indexed directly by logical page id, itself stored
on disk as pages in `data_dir/directory.dbb`. Actual data pages live in
`data_dir/<file_id>.dbb`.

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
reads back as — unambiguously mean "not yet allocated".

### Header (page 0)

```
offset  0   8      12      16       20                  24                 28              32                      36
        ┌───┬──────┬───────┬────────┬───────────────────┬──────────────────┬───────────────┬───────────────────────┬─────┐
        │magic(u64)│version│page_sz │entry_sz│entries/pg│next_logical_page │current_file_id│current_file_next_page│max_pages_per_file│ reserved (0) │
        └───┴──────┴───────┴────────┴───────────────────┴──────────────────┴───────────────┴───────────────────────┴─────┘
```

- **magic** (`0xDABBADB0D1EC7041`) also doubles as an endianness guard: it is a
  palindrome-breaking value whose byte-swap is not equal to itself.
- **version / page_size / entry_size / entries_per_page** are a geometry
  fingerprint — a mismatch on open fails fast with `DirectoryCorrupted` instead
  of silently misreading entries.
- **max_pages_per_file** is recorded at first creation and read back
  thereafter, so an existing database keeps its original file-rollover
  geometry even if the compiled-in default changes later.

### Allocation

`allocate()` hands out logical ids monotonically and rolls over to a new data
file once the current one hits `max_pages_per_file`:

```
file 1 (max_pages_per_file = 4)          file 2
┌───┬───┬───┬───┐                        ┌───┬───┬─...
│ 0 │ 1 │ 2 │ 3 │  full -> roll over ──▶ │ 4 │ 5 │
└───┴───┴───┴───┘                        └───┴───┴─...
 physical pages 0-3 of 1.dbb              physical pages 0-1 of 2.dbb
```

The crash-safety rule baked into `allocate()` is **entry before header**:

```
   allocate(id):
       1. write the entry for `id`          ── durable FIRST
       2. write the header's next_logical_page = id + 1   ── durable SECOND

   crash between 1 and 2:
       header still says "next == id"  ->  `id` is handed out again,
       its (unreferenced, orphaned) entry is silently overwritten.  SAFE.

   the reverse order would risk:
       header says "id is allocated"  but its entry was never written ->
       a caller could already be writing into an id with no real location. BAD.
```

### Read cache

`resolve()` and `allocate()` share an in-memory cache of directory pages
(`cache_: unordered_map<PageId, CachedDirectoryPage>`) so that repeated lookups
against the same 512-entry page are hash-map hits, not disk reads. The cache is
capped at `DIRECTORY_CACHE_MAX_PAGES` (4096 pages, ~16 MiB); once exceeded, all
dirty pages are flushed and the whole cache is dropped rather than maintaining
an LRU — the directory is cold relative to the buffer pool, so a
flush-and-clear is an adequate (and much simpler) substitute.

### Thread safety

A single `mutex_` guards the cache and all header state. This is intentionally
coarse: `resolve()` is a hash lookup plus two 4-byte reads once cached, so the
main cost is that a **cold** `resolve()` holds the lock across a disk read,
serializing other directory calls for its duration. `BufferPoolManager` calls
into the directory without holding its own latch specifically so this can
never form a lock cycle with the buffer pool (see
[buffer-pool-manager.md](buffer-pool-manager.md#locking-invariant)).

### Durability caveat

Like `DiskManager`, this protects against process crash, not power loss:
`writePage` is never followed by an `fsync`.
