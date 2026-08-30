# Storage engine

The storage engine is the bottom of the DabbaDB stack: everything an access
method (B+tree, heap file, ...) will eventually be built on. It is organized as
four layered submodules — see [../architecture.md](../architecture.md) for how
they fit together and how the code is laid out under `src/storage/`.

| Layer | Docs | CMake target | Responsibility |
|---|---|---|---|
| Common types    | [common.md](common.md)               | `storage_common`         | `Page`, `Result<T>` / `Error` |
| Disk I/O        | [disk-manager.md](disk-manager.md)     | `storage_disk`           | Reading/writing fixed-size pages to files |
| Page directory  | [page-directory.md](page-directory.md) | `storage_page_directory` | Mapping a logical page id to a physical `(file, page)` location |
| Buffer pool     | [buffer-pool-manager.md](buffer-pool-manager.md) | `storage_buffer_pool` | Caching pages in memory with clock replacement |
| Page guards     | [page-guard.md](page-guard.md)         | `storage_buffer_pool`    | RAII ownership of a pinned/latched page |

## Request flow

A caller never touches a `Page` directly. It asks the buffer pool for a page by
its **logical id**, gets back a guard, and the guard is what exposes the bytes:

```
 caller                 BufferPoolManager        PageDirectory        DiskManager
   │                          │                        │                  │
   │  fetchRead(logical_id)   │                         │                  │
   ├─────────────────────────▶│                         │                  │
   │                          │  resolve(logical_id)    │                  │
   │                          ├────────────────────────▶│                  │
   │                          │◀─── (file_path, page_id)┤                  │
   │                          │                         │                  │
   │                          │  readPage(file_path, page_id)              │
   │                          ├─────────────────────────────────────────────▶
   │                          │◀──────────────────────── Page ──────────────┤
   │                          │                         │                  │
   │◀──── ReadPageGuard ──────┤                         │                  │
   │  (page is pinned+latched)│                         │                  │
```

If the logical id is already resident in the buffer pool, the `resolve` /
`readPage` round trip is skipped entirely (a cache hit).

## Error handling convention

Nothing in the storage engine throws. Every fallible operation returns a
`Result<T>` (see [common.md](common.md#resultt-and-error)), and callers are
expected to check `isOk()` / `isErr()` before touching the value.
