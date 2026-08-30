# DiskManager

Module: `storage_disk` · Header: [storage/disk/disk_manager.h](/src/storage/disk/include/storage/disk/disk_manager.h) · Depends on: `storage_common`

`DiskManager` is the only piece of the storage engine that actually touches the
filesystem. It reads and writes whole [`Page`](common.md#page)s at a byte
offset derived from a `PageId`, against a file identified by path:

```
                       page_id=2
                           │
                           ▼
file on disk:  ┌─────────┬─────────┬─────────┬─────────┐
               │ page 0  │ page 1  │ page 2  │ page 3  │
               └─────────┴─────────┴─────────┴─────────┘
               0        4096      8192     12288     16384   (bytes)

offset = page_id * PAGE_SIZE = 2 * 4096 = 8192
```

## Public API

| Method | Behavior |
|---|---|
| `readPage(path, page_id)` | Reads one page. Fails with `InvalidPageNumber` if `offset + PAGE_SIZE` is past the current file size. |
| `writePage(path, page_id, page)` | Writes one page. Creates the file (and parent directories) if needed, and extends it if `page_id` is past the current end. Flushes the C++ stream buffer (`fstream::flush()`) before returning — **not** an `fsync`. |
| `closeFile(path)` | Explicitly flushes and closes one handle, evicting it from the internal cache. Not an error if the file was never opened. |
| `flushAll()` | Flushes every currently-open handle. |

## File handle cache

Opening a file is comparatively expensive, and pages against the same file are
read/written repeatedly, so `DiskManager` keeps every `std::fstream` it opens
alive in a map keyed by path:

```
DiskManager
┌───────────────────────────────────────────────┐
│ mutex_  (guards everything below)               │
│                                                  │
│ file_handles_: unordered_map<string, fstream>   │
│   "data/1.dbb"        -> fstream (open, r/w)    │
│   "data/directory.dbb"-> fstream (open, r/w)    │
└───────────────────────────────────────────────┘
```

A single `mutex_` serializes all access — every `readPage`/`writePage` call
takes it for the duration of the seek + read/write. This is a simplicity
choice, not a performance one: correctness first, and a per-file lock (or
lock-free I/O scheduling) can be layered in later without changing the public
API.

## Durability caveat

`writePage` calls `stream->flush()`, which pushes bytes from the C++ stream
buffer into the OS page cache. It does **not** call `fsync`/`fdatasync`, so
writes survive a process crash but not a power loss or OS crash. Real
durability requires adding an explicit `fsync` hook, which nothing above this
layer currently asks for.
