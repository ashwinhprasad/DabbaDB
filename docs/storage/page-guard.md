# Page guards

Module: `storage_buffer_pool` · Header: [storage/buffer_pool/page_guard.h](/src/storage/buffer_pool/include/storage/buffer_pool/page_guard.h)

`ReadPageGuard` and `WritePageGuard` are RAII wrappers returned by
[`BufferPoolManager`](buffer-pool-manager.md). A guard is the *only* way
callers ever touch a `Page`: as long as it lives, the frame is pinned
(protected from eviction) and latched (protected from concurrent conflicting
access).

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

| | `ReadPageGuard` | `WritePageGuard` |
|---|---|---|
| Latch acquired | shared (`lock_shared`) | exclusive (`lock`) |
| Access | `page()` — `const Page&` | `page()` — `const Page&` (does not dirty); `mutablePage()` — `Page&` (marks the frame dirty) |
| Concurrent readers | any number | none |
| Concurrent writers | none | none |

Both types are **move-only** (a latch has exactly one owner) and both are
**default-constructible into an "invalid" state** — required so that
`Result<ReadPageGuard>`/`Result<WritePageGuard>` (a `std::variant`) can
value-initialize. `isValid()` reports whether a guard actually owns a frame;
`drop()` releases the latch/pin early and is idempotent.

```cpp
auto result = bpm.fetchWrite(page_id);
if (result.isErr()) { /* handle */ }
auto guard = result.take();     // must bind to a named local; take() -> T&&
guard.mutablePage().write<int>(0, 42);
// guard destructor releases the exclusive latch and unpins the frame
```

## Why `mutablePage()` is a separate call

`WritePageGuard::mutablePage()` sets the frame's dirty flag before handing back
a mutable reference. Splitting "read without dirtying" (`page()`) from "intend
to modify" (`mutablePage()`) means a write guard taken just to inspect a page
(e.g. before deciding whether to modify it) does not force an unnecessary
writeback.

## Lifetime

A guard caches a raw `Page*`/`std::atomic<bool>*` into the frame array rather
than calling back into the pool on every access. This is safe because frames
live in a pointer-stable array (`std::unique_ptr<Frame[]>`, never resized) and
the pin guarantees the frame is not repurposed while the guard exists. The
owning `BufferPoolManager` must outlive every guard it hands out.
