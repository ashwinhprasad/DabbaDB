# Page Guard Usage and Move Semantics

This section provides comprehensive code examples and detailed explanations for using `ReadPageGuard` and `WritePageGuard` inside DabbaDB.

## Basic Fetching and Reading

To read a page, fetch it using `fetchRead` and read from it using convenience helpers.

```cpp
#include "storage/buffer_pool/buffer_pool_manager.h"
#include <iostream>

void readPageExample(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    // 1. Fetch the read guard which pins and shared-latches the page
    auto result = bpm.fetchRead(page_id);
    if (result.isErr()) {
        std::cerr << "Failed to fetch page: " << result.error().message << "\n";
        return;
    }

    // 2. Take ownership of the guard. 
    // CRITICAL: We must bind to a named local variable so the guard's lifetime extends to the block's end.
    storage::ReadPageGuard guard = result.take();

    // 3. Read data from the page using convenient templates
    uint32_t magic_number = guard.page().read<uint32_t>(0);
    std::cout << "Magic number: " << std::hex << magic_number << "\n";

    // 4. Guard automatically goes out of scope here:
    //    - Releases the shared latch (lock_shared)
    //    - Decrements the frame's pin_count in the buffer pool
}
```

## Basic Modifying (Writing) and Dirty Tracking

When writing, we fetch an exclusive guard. To avoid unnecessary writebacks, DabbaDB splits "read without dirtying" (`page()`) from "intend to modify" (`mutablePage()`).

```cpp
#include "storage/buffer_pool/buffer_pool_manager.h"

storage::Result<void> writePageExample(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    // 1. Fetch exclusive write guard
    auto result = bpm.fetchWrite(page_id);
    if (result.isErr()) {
       return storage::Result<void>::err(result.error());
    }
    
    storage::WritePageGuard guard = result.take();

    // 2. Optional: inspect before writing. Calling page() DOES NOT dirty the frame!
    uint32_t current_version = guard.page().read<uint32_t>(0);
    if (current_version >= 100) {
        // Return without modifying. Because we never called mutablePage(), 
        // the frame remains clean. The background flusher won't write it back unnecessarily.
        return storage::Result<void>::ok();
    }

    // 3. Perform a write. mutablePage() marks the frame dirty under relaxed atomic ordering.
    auto& page = guard.mutablePage();
    page.write<uint32_t>(0, current_version + 1);
    page.write<double>(8, 3.14159);

    return storage::Result<void>::ok();
}
```

## Move Semantics and Lifetime Transfer

Guards are **move-only** types due to the unique ownership of latch/pin status. Let's see how move semantics behave.

### 1. Move Construction

```cpp
void transferOwnershipExample(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    auto result = bpm.fetchRead(page_id);
    storage::ReadPageGuard original = result.take();
    
    // original is now valid
    assert(original.isValid());

    // Move construction transfers the pin and the latch
    storage::ReadPageGuard moved(std::move(original));

    // original is now INVALID (moved-from state), but safe to destroy
    assert(!original.isValid());
    assert(moved.isValid());

    // moved's destructor will release the frame's latch and pin
}
```

### 2. Move Assignment

Move assignment releases the destination's current frame (if valid) before taking over the source's frame:

```cpp
void moveAssignmentExample(storage::BufferPoolManager& bpm, storage::LogicalPageId page1, storage::LogicalPageId page2) {
    auto res1 = bpm.fetchRead(page1);
    auto res2 = bpm.fetchRead(page2);

    storage::ReadPageGuard guard1 = res1.take();
    storage::ReadPageGuard guard2 = res2.take();

    // Guard 1 owns page1, Guard 2 owns page2.
    // Assigning guard2 to guard1:
    //   1. guard1 releases/unpins page1.
    //   2. guard1 takes ownership of page2 latch & pin.
    //   3. guard2 becomes invalid.
    guard1 = std::move(guard2);

    assert(guard1.pageId() == page2);
    assert(!guard2.isValid());
}
```

### 3. Early Dropping (`drop()`)

If you want to release the pin and latch early to avoid keeping them held during a long-running CPU task, use `drop()`:

```cpp
void earlyDropExample(storage::BufferPoolManager& bpm, storage::LogicalPageId page_id) {
    auto result = bpm.fetchRead(page_id);
    storage::ReadPageGuard guard = result.take();

    // Read the critical data
    uint64_t session_token = guard.page().read<uint64_t>(16);

    // Release the shared latch immediately so other threads can write to this page
    guard.drop();
    assert(!guard.isValid());

    // Do expensive computation that doesn't need the page
    doHeavyCPUTask(session_token); 
}
```
