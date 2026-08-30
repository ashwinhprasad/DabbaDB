// src/storage/buffer_pool/include/storage/buffer_pool/buffer_pool_manager.h
#pragma once

#include "storage/disk/disk_manager.h"
#include "storage/common/page.h"
#include "storage/page_directory/page_directory.h"
#include "storage/buffer_pool/page_guard.h"
#include "storage/common/result.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace storage {

// ─── Frame ────────────────────────────────────────────────────────────────────

// One slot in the buffer pool.
//
// Non-copyable and NON-MOVABLE, because std::shared_mutex is neither. That is
// why frames live in a unique_ptr<Frame[]> rather than a std::vector: a vector
// would compile today but invites a later push_back/resize that cannot.
struct Frame {
    Page             page{};
    LogicalPageId    logical_page_id{INVALID_LOGICAL_PAGE_ID};

    // Cached at load time so eviction and flushing never have to call back into
    // the PageDirectory (which would mean taking its lock while holding ours).
    PhysicalLocation location{};

    // The four fields below are guarded by BufferPoolManager::latch_.
    //
    // pin_count is a plain integer, NOT an atomic, on purpose: eviction needs
    // "observe pin_count == 0 AND claim the frame" to be a single atomic step,
    // and an atomic counter reintroduces a TOCTOU race against a concurrent
    // fetch that pins between the check and the claim.
    uint32_t pin_count{0};
    bool     reference_bit{false}; // the clock bit
    bool     valid{false};         // false => free or mid-load, not in page_table_

    // Atomic because WritePageGuard::mutablePage() sets it while holding only
    // the frame latch, never latch_.
    std::atomic<bool> is_dirty{false};

    // Guards the CONTENT of `page` only — never the metadata above.
    std::shared_mutex latch;
};

// ─── BufferPoolStats ──────────────────────────────────────────────────────────

struct BufferPoolStats {
    uint64_t hits{0};
    uint64_t misses{0};
    uint64_t evictions{0};
    uint64_t dirty_writebacks{0};
    uint64_t flush_cycles{0};
    uint64_t flush_errors{0};
};

// ─── BufferPoolManager ────────────────────────────────────────────────────────

// A clock-replacement buffer pool over logical page ids.
//
// Pages are addressed logically; a PageDirectory translates each id to a
// (file, page) location, and a DiskManager moves the bytes. Callers never see a
// Page directly — they get a ReadPageGuard or WritePageGuard which pins the
// frame for its lifetime and releases it on scope exit.
//
// LIFETIME: the BufferPoolManager must outlive every guard it hands out.
//
// REENTRANCY: these methods are not reentrant with respect to guards you already
// hold. Fetching the same page twice on one thread, or calling flushPage(X)
// while holding a write guard on X, self-deadlocks.
class BufferPoolManager {
public:
    using Duration = std::chrono::milliseconds;

    // A flush_interval of zero disables the background flusher entirely — use
    // that in tests that need deterministic control over when pages hit disk.
    BufferPoolManager(std::size_t    pool_size,
                      DiskManager&   disk_manager,
                      PageDirectory& page_directory,
                      Duration       flush_interval = Duration{200});

    // ── Rule of five ──────────────────────────────────────────────────────────
    // Owns a thread, a mutex, and an array of shared_mutexes: neither copyable
    // nor movable.
    BufferPoolManager(const BufferPoolManager&)            = delete;
    BufferPoolManager& operator=(const BufferPoolManager&) = delete;
    BufferPoolManager(BufferPoolManager&&)                 = delete;
    BufferPoolManager& operator=(BufferPoolManager&&)      = delete;

    // Stops and joins the flusher, then flushes every dirty frame.
    ~BufferPoolManager();

    // ── Public API ────────────────────────────────────────────────────────────
    //
    // The returned guards are move-only, so callers must use Result::take() —
    // Result::value() returns a const reference and cannot yield ownership.
    // Bind the Result to a named local first; take() returns T&&, so
    // `auto&& g = bpm.fetchWrite(id).take();` would dangle.
    [[nodiscard]] Result<ReadPageGuard>  fetchRead(LogicalPageId page_id);
    [[nodiscard]] Result<WritePageGuard> fetchWrite(LogicalPageId page_id);

    // Allocates a new logical page via the PageDirectory, installs a zero-filled
    // frame for it, and returns it exclusively latched. The frame is installed
    // already dirty, so the page reaches disk even if the caller never calls
    // mutablePage().
    [[nodiscard]] Result<WritePageGuard> newPage();

    // Like newPage(), but allocates the page in a specific file. The file_name
    // should be a simple name like "table_users" (no path, no extension).
    // Use this to ensure table isolation - each table in its own file.
    [[nodiscard]] Result<WritePageGuard> newPage(const std::string& file_name);

    // Writes one page through to disk if it is resident and dirty. Not an error
    // if the page is not resident. Does not fsync.
    Result<void> flushPage(LogicalPageId page_id);

    // Writes every dirty resident page through, then flushes the page directory
    // and the DiskManager's stream buffers.
    Result<void> flushAll();

    std::size_t     poolSize() const { return pool_size_; }
    BufferPoolStats stats() const;

    // The most recent error hit by the background flusher, which cannot return
    // a Result of its own.
    std::optional<Error> lastFlushError() const;

private:
    friend class ReadPageGuard;
    friend class WritePageGuard;

    // ── Guard callbacks ───────────────────────────────────────────────────────
    void releaseRead(FrameId frame_index);
    void releaseWrite(FrameId frame_index);
    void unpinFrame(FrameId frame_index);

    // ── Internals ─────────────────────────────────────────────────────────────
    Result<FrameId> fetchInternal(LogicalPageId page_id);
    Result<FrameId> loadIntoFrame(LogicalPageId           page_id,
                                  const PhysicalLocation& location,
                                  bool                    zero_fill);
    Result<FrameId> abortLoad(LogicalPageId page_id, FrameId frame_index, Error error);
    Result<FrameId> findVictim();  // requires latch_
    Result<void>    flushFrame(FrameId frame_index, bool blocking);
    void            flushDirtyFrames();
    void            flusherLoop();
    void            recordFlushError(const Error& error);

    const std::size_t pool_size_;
    DiskManager&      disk_manager_;
    PageDirectory&    page_directory_;

    std::unique_ptr<Frame[]> frames_;

    // THE pool latch. Protects page_table_, free_list_, clock_hand_, loading_,
    // stats_, and every frame's pin_count / reference_bit / valid /
    // logical_page_id / location.
    //
    // INVARIANT L1: latch_ is NEVER held while acquiring, or while holding, any
    // Frame::latch. This is stronger than a lock ordering — the two lock classes
    // are never nested at all — which makes deadlock between them structurally
    // impossible. Every disk read and write therefore happens with latch_
    // released.
    mutable std::mutex                         latch_;
    std::unordered_map<LogicalPageId, FrameId> page_table_;
    std::vector<FrameId>                       free_list_;
    FrameId                                    clock_hand_{0};

    // Reservation set: at most one in-flight load per logical page. This both
    // prevents a thundering herd of duplicate reads and — the real reason it
    // exists — closes a silent stale-install race, where a descheduled loader
    // would overwrite a newer version of the page that was loaded, dirtied,
    // flushed, and evicted while it slept.
    std::unordered_set<LogicalPageId> loading_;
    std::condition_variable           load_cv_;

    BufferPoolStats stats_{};

    // ── Background flusher ────────────────────────────────────────────────────
    const Duration          flush_interval_;
    std::mutex              flush_mutex_; // separate from latch_ on purpose
    std::condition_variable flush_cv_;
    std::atomic<bool>       stop_{false};
    mutable std::mutex      flush_error_mutex_;
    std::optional<Error>    last_flush_error_;
    std::thread             flusher_thread_; // declared last; started last
};

} // namespace storage
