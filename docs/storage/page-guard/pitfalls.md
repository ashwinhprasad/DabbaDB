# Page Guard Pitfalls & Best Practices

Page guards protect your program from race conditions and memory corruption by pinning and latching frames automatically. However, they come with unique lifetime, referencing, and dependency rules. Violating these rules can lead to hard-to-debug self-deadlocks, dangling references, or unexpected cache behavior.

---

## 1. Dangling References on Temporary Results (`take()`)

### The Bug

Guards are move-only, so `Result::value()` returns a `const ReadPageGuard&` which cannot yield ownership. Callers must use `Result::take()` to extract the guard. 
Using `take()` directly on a temporary `Result` inside `auto&&` can let the temporary `Result` expire, causing a dangling reference or immediate destruction:

```cpp
// ❌ BUG: auto&& binds to a temporary rvalue, which may lead to dangling references
auto&& guard = bpm.fetchRead(page_id).take(); // DANGEROUS / INVALID!
```

### The Fix

Always bind the `Result` to a named local variable first, or store the returned guard directly with `auto` or a explicit type:

```cpp
//  CORRECT
auto result = bpm.fetchRead(page_id);
if (result.isOk()) {
    auto guard = result.take(); // Safely moves out of the result
    // ...
}

// Or inside helper functions returning Result<PageGuard>:
storage::Result<storage::ReadPageGuard> getPage(storage::BufferPoolManager& bpm) {
    return bpm.fetchRead(42); // Safe to return directly, compiler performs RVO
}
```

---

## 2. Reentrancy and Self-Deadlocks

DabbaDB's `BufferPoolManager` locks are not reentrant across the same thread.

### The Bug (Double Pin / Double Latch)

Fetching the same page twice on the same thread *self-deadlocks*:

```cpp
void deadlocking_function(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    // ❌ WRONG: Fetching page_id for reading
    auto guard1 = bpm.fetchRead(page_id).take();

    // ... some other code ...

    // ❌ SELF-DEADLOCK! This second fetch attempts to lock the frame's shared_mutex.
    // If a concurrent thread requested an exclusive lock in between or if guard1 is a WritePageGuard,
    // this thread will block indefinitely waiting for its own first latch to be released.
    auto guard2 = bpm.fetchRead(page_id).take();
}
```

### The Bug (Flush during Guard Possession)

Executing `flushPage(X)` while holding a write guard on `X` causes a self-deadlock because `flushPage` tries to read the page, which requires acquiring a shared latch while the same thread holds an exclusive latch!

```cpp
void flush_deadlock(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    auto guard = bpm.fetchWrite(page_id).take();
    guard.mutablePage().write<int>(0, 100);

    // ❌ SELF-DEADLOCK! flushPage tries to read the page content, which blocks on the exclusive latch
    bpm.flushPage(page_id); 
}
```

---

## 3. Unnecessary Dirtying / False Writebacks

### The Bug

Always calling `mutablePage()` regardless of whether you actually wrote data forces unnecessary writeback cycles. The flusher thread will write the frame back to disk even if no bytes changed.

```cpp
void redundant_dirtying(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    auto guard = bpm.fetchWrite(page_id).take();

    // ❌ WRONG: Obtaining mutable reference immediately
    auto& page = guard.mutablePage(); // Marks the frame dirty under the hood!

    int val = page.read<int>(0);
    if (val == 42) {
        return; // Early return, but the frame is ALREADY flagged dirty and will be written back!
    }
    page.write<int>(0, 42);
}
```

### The Fix

Always inspect the page through `page()` first. Only obtain `mutablePage()` when a mutation is strictly required:

```cpp
void correct_dirtying(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    auto guard = bpm.fetchWrite(page_id).take();

    //  CORRECT: Read without dirtying
    int val = guard.page().read<int>(0);
    if (val == 42) {
        return; // Guard goes out of scope; frame remains completely clean!
    }

    // Only mark dirty now when writing is guaranteed
    guard.mutablePage().write<int>(0, 42);
}
```

---

## 4. Keeping Guards Across Await / Long Operations

Keeping pages pinned and latched for long periods starves the buffer pool. If the pool size is 10, and 10 threads hold a page guard without releasing it, any request for a new page will fail with `BufferPoolFull`.

### The Fix

Keep the guard's scope as narrow as possible. Cache values on the stack or local variables, then drop the guard:

```cpp
void narrow_scope_example(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    // Narrow scope
    uint32_t val;
    {
        auto guard = bpm.fetchRead(page_id).take();
        val = guard.page().read<uint32_t>(0);
        // guard automatically goes out of scope and drops latch/pin
    }

    // Do lengthy calculations containing network/terminal calls safely 
    // without blocking or pinning buffer pool frames!
    processValue(val);
}
```
