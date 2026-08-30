// src/storage/include/storage/page_guard.h
// src/storage/buffer_pool/include/storage/buffer_pool/page_guard.h
#pragma once

#include "storage/common/page.h"
#include "storage/page_directory/page_directory.h" // for LogicalPageId

#include <atomic>
#include <cstdint>
#include <limits>

namespace storage {

class BufferPoolManager;

using FrameId = uint32_t;
inline constexpr FrameId INVALID_FRAME_ID = std::numeric_limits<FrameId>::max();

// ─── ReadPageGuard ────────────────────────────────────────────────────────────

// RAII holder of a SHARED latch plus a pin on one buffer-pool frame. The page is
// guaranteed resident and unevictable for exactly as long as the guard lives.
//
// Move-only. A default-constructed or moved-from guard is "invalid": accessors
// are undefined on it, but destroying or dropping it is a harmless no-op.
//
// The owning BufferPoolManager must outlive every guard it hands out.
class ReadPageGuard {
public:
    // An invalid guard. This is REQUIRED, not merely convenient: Result<T>::ok()
    // and ::err() both begin with `Result r;`, which value-initialises
    // std::variant<T, Error> — i.e. alternative 0, which is T. Without a default
    // constructor, Result<ReadPageGuard> would not compile.
    ReadPageGuard() = default;

    // ── Rule of five ──────────────────────────────────────────────────────────
    // Non-copyable: a latch has exactly one owner.
    ReadPageGuard(const ReadPageGuard&)            = delete;
    ReadPageGuard& operator=(const ReadPageGuard&) = delete;
    ReadPageGuard(ReadPageGuard&& other) noexcept;
    ReadPageGuard& operator=(ReadPageGuard&& other) noexcept;
    ~ReadPageGuard();

    // ── Public API ────────────────────────────────────────────────────────────
    bool          isValid() const { return bpm_ != nullptr; }
    LogicalPageId pageId()  const { return page_id_; }

    // Precondition: isValid().
    const Page& page() const { return *page_; }

    // Releases the latch and the pin early. Idempotent; leaves the guard invalid.
    void drop();

private:
    friend class BufferPoolManager;

    ReadPageGuard(BufferPoolManager* bpm, FrameId frame_index,
                  LogicalPageId page_id, const Page* page)
        : bpm_(bpm), frame_index_(frame_index), page_id_(page_id), page_(page) {}

    // Caching the Page* rather than calling back into the pool keeps page()
    // header-only. It is safe because frames live in a pointer-stable array and
    // the pin prevents the frame being repurposed underneath us.
    BufferPoolManager* bpm_{nullptr};
    FrameId            frame_index_{INVALID_FRAME_ID};
    LogicalPageId      page_id_{INVALID_LOGICAL_PAGE_ID};
    const Page*        page_{nullptr};
};

// ─── WritePageGuard ───────────────────────────────────────────────────────────

// RAII holder of an EXCLUSIVE latch plus a pin. Same lifetime rules as
// ReadPageGuard; mutablePage() additionally marks the frame dirty.
class WritePageGuard {
public:
    WritePageGuard() = default;

    // ── Rule of five ──────────────────────────────────────────────────────────
    WritePageGuard(const WritePageGuard&)            = delete;
    WritePageGuard& operator=(const WritePageGuard&) = delete;
    WritePageGuard(WritePageGuard&& other) noexcept;
    WritePageGuard& operator=(WritePageGuard&& other) noexcept;
    ~WritePageGuard();

    // ── Public API ────────────────────────────────────────────────────────────
    bool          isValid() const { return bpm_ != nullptr; }
    LogicalPageId pageId()  const { return page_id_; }

    // Read without dirtying the frame. Precondition: isValid().
    const Page& page() const { return *page_; }

    // Marks the frame dirty, so the flusher will write it back. Call this only
    // when you actually intend to modify the page.
    //
    // Relaxed ordering suffices: the exclusive frame latch already provides the
    // happens-before edge with any reader, and the atomic exists only to keep
    // the flag itself race-free (the flusher reads it under the pool latch).
    Page& mutablePage() {
        is_dirty_->store(true, std::memory_order_relaxed);
        return *page_;
    }

    void drop();

private:
    friend class BufferPoolManager;

    WritePageGuard(BufferPoolManager* bpm, FrameId frame_index,
                   LogicalPageId page_id, Page* page, std::atomic<bool>* is_dirty)
        : bpm_(bpm), frame_index_(frame_index), page_id_(page_id),
          page_(page), is_dirty_(is_dirty) {}

    BufferPoolManager* bpm_{nullptr};
    FrameId            frame_index_{INVALID_FRAME_ID};
    LogicalPageId      page_id_{INVALID_LOGICAL_PAGE_ID};
    Page*              page_{nullptr};
    std::atomic<bool>* is_dirty_{nullptr};
};

} // namespace storage
