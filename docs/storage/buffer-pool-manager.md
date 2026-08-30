# BufferPoolManager

Module: `storage_buffer_pool` · Header: [storage/buffer_pool/buffer_pool_manager.h](/src/storage/buffer_pool/include/storage/buffer_pool/buffer_pool_manager.h) · Depends on: `storage_common`, `storage_disk`, `storage_page_directory`

The buffer pool is the in-memory cache sitting between callers and disk. It
holds a fixed number of **frames**, each of which can hold one page's worth of
bytes, and uses **clock replacement** to decide what to evict when it needs a
free frame.

```
BufferPoolManager (pool_size = 4)
┌──────────────────────────────────────────────────────────────────┐
│ frames_: Frame[4]                                                │
│                                                                  │
│  frame 0        frame 1        frame 2        frame 3            │
│ ┌─────────┐   ┌─────────┐   ┌─────────┐   ┌─────────┐            │
│ │ page 17  │   │ (empty)  │   │ page 4   │   │ page 9   │        │
│ │ pin=1    │   │          │   │ pin=0    │   │ pin=0    │        │
│ │ ref=true │   │          │   │ ref=false│   │ ref=true │        │
│ │ dirty=1  │   │          │   │ dirty=0  │   │ dirty=1  │        │
│ └─────────┘   └─────────┘   └─────────┘   └─────────┘            │
│                                                                  │
│ page_table_: {17 -> 0, 4 -> 2, 9 -> 3}     free_list_: [1]       │
└──────────────────────────────────────────────────────────────────┘
```

## Public API

| Method | Behavior |
|---|---|
| `fetchRead(id)` | Returns a `ReadPageGuard` (shared latch). Loads the page if it isn't resident. |
| `fetchWrite(id)` | Returns a `WritePageGuard` (exclusive latch). |
| `newPage()` | Allocates a fresh logical id via the `PageDirectory`, installs a zero-filled, already-dirty frame, and returns it exclusively latched. |
| `flushPage(id)` | Writes the page through to disk if resident and dirty; a no-op otherwise. |
| `flushAll()` | Flushes every dirty frame, then the page directory, then the `DiskManager`. |
| `stats()` | Snapshot of hit/miss/eviction/writeback counters. |

Callers never see a raw `Page`. They receive a
[page guard](page-guard.md), which pins the frame and holds its latch for
exactly the guard's lifetime.

## Fetch path

```
fetchRead(id) / fetchWrite(id)
        │
        ▼
  is `id` in page_table_?
        │
   ┌────┴─────┐
  yes         no
   │           │
   ▼           ▼
 pin it   is someone else already loading `id`?
 (hit)      │
            ├─ yes -> wait on load_cv_, then re-check from the top
            │
            └─ no  -> reserve `id` in loading_ (this thread is now the loader)
                       │
                       ▼
                 PageDirectory::resolve(id)   (off the pool latch)
                       │
                       ▼
                 pick a victim frame (clock sweep, see below)
                       │
                       ▼
                 if victim was dirty: DiskManager::writePage (write back)
                       │
                       ▼
                 DiskManager::readPage(location)   (off the pool latch)
                       │
                       ▼
                 publish: page_table_[id] = frame, loading_.erase(id)
                       │
                       ▼
                 wake all waiters (load_cv_.notify_all())
```

The `loading_` reservation set exists to close a race, not just to avoid
duplicate reads: without it, a thread descheduled mid-load could overwrite a
newer version of the same page that was loaded, dirtied, flushed and evicted
again while it slept.

## Clock replacement

`findVictim()` implements clock (second-chance) replacement:

```
                 clock_hand_
                      │
                      ▼
        ┌───┬───┬───┬───┬───┐
        │ f0│ f1│ f2│ f3│ f4│   ref bits: 1  0  1  0  1
        └───┴───┴───┴───┴───┘

  sweep 1: pinned?  -> skip
           ref=1?   -> clear ref bit, skip (second chance)
           ref=0?   -> EVICT this frame
```

Order of preference inside `findVictim()`:

1. **Free list** — genuinely unused frames are handed out before anything is
   evicted.
2. **Clock sweep (up to 2 full rotations)** — skips pinned frames, clears the
   reference bit on frames with `reference_bit == true` (their second chance),
   and evicts the first frame found with `pin_count == 0 && reference_bit ==
   false`.
3. **Fallback sweep (ignoring reference bits)** — guarantees the function is
   *exact*: if any frame currently has `pin_count == 0`, it will be found and
   returned, even if a page kept getting re-touched between the two clock
   sweeps above.
4. **`BufferPoolFull`** — returned only if literally every frame is pinned.
   The pool never blocks waiting for a frame to free up, because blocking here
   would deadlock a caller doing latch-crabbing (holding a parent page latch
   while fetching a child).

## Locking invariant

Two lock classes exist and are never nested:

- **`latch_`** — one mutex per pool, guarding `page_table_`, `free_list_`,
  `clock_hand_`, `loading_`, `stats_`, and each frame's bookkeeping fields
  (`pin_count`, `reference_bit`, `valid`, `logical_page_id`, `location`).
- **`Frame::latch`** — one `shared_mutex` per frame, guarding only the page
  *content*.

**Invariant L1: `latch_` is never held while acquiring or holding any
`Frame::latch`.** The two are never nested at all, which makes deadlock
between them structurally impossible, and means every disk read/write happens
with `latch_` released — so one slow disk I/O never blocks unrelated fetches.

```
   fetchRead():
     lock(latch_) -> pin frame -> unlock(latch_)
                                       │
                                       ▼
                          frame.latch.lock_shared()   (latch_ NOT held here)
```

## Background flusher

A dedicated thread periodically walks every frame and flushes dirty ones
(non-blocking: `try_lock_shared`, skipping frames a writer currently holds).
`flush_interval = 0` disables it entirely, which tests use for deterministic
control over when pages hit disk. The destructor stops and joins this thread
*before* performing one final blocking `flushAll()`.

```
   every flush_interval:
       for each frame:
           if dirty and not write-latched:
               snapshot page, clear dirty bit, write to disk (no locks held)
```

## Durability

`flushAll()` calls, in order: every frame's writeback, then
`PageDirectory::flush()`, then `DiskManager::flushAll()`. None of these issue
an `fsync` — see the durability caveats in [disk-manager.md](disk-manager.md#durability-caveat)
and [page-directory.md](page-directory.md#durability-caveat).
