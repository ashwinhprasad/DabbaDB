# Page guards Index

Module: `storage_buffer_pool` · Header: [src/storage/buffer_pool/include/storage/buffer_pool/page_guard.h](src/storage/buffer_pool/include/storage/buffer_pool/page_guard.h)

`ReadPageGuard` and `WritePageGuard` are RAII wrappers returned by `BufferPoolManager`. A guard is the *only* way callers ever touch a `Page`: as long as it lives, the frame is pinned (protected from eviction) and latched (protected from concurrent conflicting access).

```
 BufferPoolManager::fetchRead(id)
        │
        ▼
 ┌─────────────────────────────┐
 │ frame is pinned              │   pin_count += 1, under latch_
 │ frame.latch.lock_shared()    │   content latch acquired
 └─────────────────────────────┘
        │
        ▼
   ReadPageGuard  ── lives on the caller's stack ──▶  guard goes out of scope
        │                                                     │
        │  page()  -> const Page&                             ▼
        │                                          frame.latch.unlock_shared()
        │                                          pin_count -= 1, under latch_
```

## Guard Types comparison

| Feature | `ReadPageGuard` | `WritePageGuard` |
|---|---|---|
| Latch acquired | shared (`lock_shared`) | exclusive (`lock`) |
| Access | `page()` — `const Page&` | `page()` — `const Page&` (does not dirty)<br>`mutablePage()` — `Page&` (marks the frame dirty) |
| Concurrent readers | any number | none |
| Concurrent writers | none | none |

Both types are **move-only** (a latch has exactly one owner) and both are **default-constructible into an "invalid" state** — required so that `Result<ReadPageGuard>`/`Result<WritePageGuard>` (a `std::variant`) can value-initialize. `isValid()` reports whether a guard actually owns a frame; `drop()` releases the latch/pin early and is idempotent.

## Expanded Documentation sections

The page guard documentation has been expanded into multiple comprehensive guides covering detailed examples and usages:

1. **[docs/storage/page-guard/usage.md](docs/storage/page-guard/usage.md)**: Basic usage, initialization, dirty page management, and C++ move semantics.
2. **[docs/storage/page-guard/coupling.md](docs/storage/page-guard/coupling.md)**: Concurrency patterns such as latch coupling / latch crabbing for tree/list traversals.
3. **[docs/storage/page-guard/pitfalls.md](docs/storage/page-guard/pitfalls.md)**: Common pitfalls (like dangling references, self-deadlocks, and unnecessary dirtying) and how to avoid them.

## Lifetime

A guard caches a raw `Page*`/`std::atomic<bool>*` into the frame array rather than calling back into the pool on every access. This is safe because frames live in a pointer-stable array (`std::unique_ptr<Frame[]>`, never resized) and the pin guarantees the frame is not repurposed while the guard exists. The owning `BufferPoolManager` must outlive every guard it hands out.
