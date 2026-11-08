# Latch Coupling (Latch Crabbing)

For concurrent structures like B+Trees, Skip Lists, or Linked Pages, holding locks on all nodes from root to leaf limits concurrent throughput. Instead, we use a technique called **latch coupling** (or **latch crabbing**):
1. Acquire a lock on the parent.
2. Acquire a lock on the child.
3. If the child is "safe" (cannot split/merge/redistribute), release the parent's lock.

With DabbaDB's page guards, this protocol translates beautifully to scoping and move assignment.

## Shared Latch Coupling (Traversal)

For reading down a linked chain or index tree, we only need shared locks:

```cpp
#include "storage/buffer_pool/buffer_pool_manager.h"
#include <iostream>

struct NodeHeader {
    storage::LogicalPageId next_page_id;
    uint32_t key_count;
};

// Traverses a linked page chain to find a target value
bool searchInLinkedChain(storage::BufferPoolManager& bpm, storage::LogicalPageId head_id, uint32_t target_key) {
    auto head_res = bpm.fetchRead(head_id);
    if (head_res.isErr()) return false;

    storage::ReadPageGuard current_guard = head_res.take();

    while (current_guard.isValid()) {
        const NodeHeader header = current_guard.page().read<NodeHeader>(0);
        
        // Let's search inside the current page (represented dummy search)
        if (searchLocalKeys(current_guard.page(), target_key)) {
            return true;
        }

        if (header.next_page_id == storage::INVALID_LOGICAL_PAGE_ID) {
            break; // reached end of chain
        }

        // LATCH COUPLING:
        // 1. Fetch the next page's guard. While we fetch, we still hold the share latch on `current_guard`.
        auto next_res = bpm.fetchRead(header.next_page_id);
        if (next_res.isErr()) {
            break; 
        }

        storage::ReadPageGuard next_guard = next_res.take();

        // 2. Assigning next_guard to current_guard releases/unpins the old page,
        // while safely keeping the new page's latch locked continuously.
        current_guard = std::move(next_guard);
    }

    return false;
}
```

## Exclusive Latch Coupling (Writer Crabbing)

When inserting into or deleting from an index, we may need to acquire exclusive write locks step-by-step. If a child node is "safe" (e.g., has space to insert without splitting), we can discard the write guard on the parent.

```cpp
#include "storage/buffer_pool/buffer_pool_manager.h"

struct BPlusNode {
    uint32_t keys[10];
    uint32_t size;
    storage::LogicalPageId children[11];
};

bool isSafeNodeForInsert(const storage::Page& page) {
    auto node = page.read<BPlusNode>(0);
    return node.size < 10; // Max size is 10, so < 10 means it won't split!
}

storage::Result<void> insertBPlusTreeCoupling(storage::BufferPoolManager& bpm, 
                                             storage::LogicalPageId root_id, 
                                             uint32_t key) {
    auto root_res = bpm.fetchWrite(root_id);
    if (root_res.isErr()) return storage::Result<void>::err(root_res.error());

    storage::WritePageGuard parent_guard = root_res.take();

    // Traverse down to child
    storage::LogicalPageId child_id = findChildId(parent_guard.page(), key);

    auto child_res = bpm.fetchWrite(child_id);
    if (child_res.isErr()) return storage::Result<void>::err(child_res.error());

    storage::WritePageGuard child_guard = child_res.take();

    // LATCH CRABBING check:
    // If the child is safe (won't split), we can release all ancestry locks up to this point!
    if (isSafeNodeForInsert(child_guard.page())) {
        parent_guard.drop(); // Release exclusive lock on root early so other writers can proceed!
    }

    // Continue down, modify child node...
    auto& child_page = child_guard.mutablePage();
    insertLocalKey(child_page, key);

    return storage::Result<void>::ok();
}
```
