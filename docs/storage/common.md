# Common types

Module: `storage_common` (header-only) · Headers: [storage/common/page.h](/src/storage/common/include/storage/common/page.h), [storage/common/result.h](/src/storage/common/include/storage/common/result.h)

These are the two value types every other storage submodule is built on. They
have no dependencies of their own, which is what lets `storage_disk`,
`storage_page_directory` and `storage_buffer_pool` each depend only on the
pieces they actually need.

## `Page`

A `Page` is the fixed-size, fundamental unit of I/O. Every read and write in
the system moves exactly one `Page` (4096 bytes, matching the typical OS page
size):

```
Page (PAGE_SIZE = 4096 bytes)
┌────────────────────────────────────────────────────────────┐
│  raw byte array, std::array<std::byte, 4096>                │
│  zero-filled on construction                                 │
└────────────────────────────────────────────────────────────┘
        ▲                       ▲                     ▲
        │                       │                     │
   raw() / data()      write<T>(offset, value)   read<T>(offset)
   (bulk access,        (memcpy value in           (memcpy value out
    used by DiskManager  at a byte offset)           of a byte offset)
    for the actual I/O)
```

`write<T>`/`read<T>` are thin `memcpy` wrappers used to lay out typed fields at
fixed byte offsets (e.g. the directory header in
[page-directory.md](page-directory.md)). The caller is responsible for keeping
`offset + sizeof(T) <= PAGE_SIZE`; there is no bounds check.

`Page` never changes size once a database exists on disk — `PAGE_SIZE` is a
compile-time constant baked into every on-disk format above it.

## `Result<T>` and `Error`

Nothing in the storage engine uses exceptions. Every operation that can fail
returns a `Result<T>`, which is a thin `std::variant<T, Error>`:

```
Result<T>
┌───────────────────────────────┐
│  variant<T, Error>            │
├───────────────────────────────┤
│ isOk()  -> holds T            │
│ isErr() -> holds Error        │
│ value() -> const T&  (isOk)   │
│ take()  -> T&&       (isOk)   │
│ error() -> const Error& (isErr)│
└───────────────────────────────┘
```

`Result<void>` is a specialization for operations with no success payload
(just `ok()` / `err(Error)`).

Usage pattern seen throughout the codebase:

```cpp
auto result = diskManager.readPage(path, page_id);
if (result.isErr()) {
    return Result<X>::err(result.error());
}
Page page = result.take();   // move out; value() would only give a const ref
```

`take()` returns `T&&`, so it must be bound to a named local — never chained
directly onto a temporary `Result`, which would dangle.

`Error` is a `{Code, std::string message}` pair. The `Code` enum is the thing
callers branch on; the message is for logs/diagnostics only:

| Code | Meaning |
|---|---|
| `FileOpenFailed` | Could not open/create a backing file |
| `ReadFailed` / `WriteFailed` | The underlying `fstream` operation failed |
| `SeekFailed` | Could not seek to the byte offset for a page |
| `InvalidPageNumber` | Requested page is past the end of the file |
| `InvalidPageContent` | Reserved for future use (e.g. checksum mismatch) |
| `InvalidLogicalPageId` | Logical id is out of range or the reserved sentinel |
| `PageNotAllocated` | Logical id is in range but has no backing location yet |
| `DirectoryCorrupted` | Bad magic/version/geometry, or a truncated directory file |
| `BufferPoolFull` | Every frame is pinned; nothing could be evicted |
| `OutOfSpace` | Logical id space or file id space is exhausted |
