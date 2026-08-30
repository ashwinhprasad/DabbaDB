// src/storage/buffer_pool/src/buffer_pool_manager.cpp
#include "storage/buffer_pool/buffer_pool_manager.h"

#include <sstream>
#include <utility>

namespace storage {

// ─── Construction ─────────────────────────────────────────────────────────────

BufferPoolManager::BufferPoolManager(std::size_t    pool_size,
                                     DiskManager&   disk_manager,
                                     PageDirectory& page_directory,
                                     Duration       flush_interval)
    : pool_size_(pool_size == 0 ? 1 : pool_size), // no exceptions available to reject 0
      disk_manager_(disk_manager),
      page_directory_(page_directory),
      frames_(std::make_unique<Frame[]>(pool_size_)),
      flush_interval_(flush_interval) {

    free_list_.reserve(pool_size_);
    // Reverse order so that frame 0 is popped first, which keeps the simple
    // tests predictable.
    for (std::size_t i = pool_size_; i > 0; --i) {
        free_list_.push_back(static_cast<FrameId>(i - 1));
    }

    // Started at the very end of the constructor BODY, never in the member-init
    // list, where later members would still be uninitialised when the thread
    // begins touching them.
    if (flush_interval_.count() > 0) {
        flusher_thread_ = std::thread([this] { flusherLoop(); });
    }
}

BufferPoolManager::~BufferPoolManager() {
    {
        std::lock_guard<std::mutex> lock(flush_mutex_);
        stop_.store(true, std::memory_order_release);
    }
    flush_cv_.notify_all();

    if (flusher_thread_.joinable()) {
        flusher_thread_.join(); // join BEFORE the final flush
    }

    // Best effort: a destructor cannot report a Result. Outstanding pins at this
    // point mean a guard outlived the pool, which is a caller bug; we do not
    // assert (no exceptions here), and the dirty data has already been written.
    (void)flushAll();
}

// ─── Public API ───────────────────────────────────────────────────────────────

Result<ReadPageGuard> BufferPoolManager::fetchRead(LogicalPageId page_id) {
    auto frame_result = fetchInternal(page_id);
    if (frame_result.isErr()) {
        return Result<ReadPageGuard>::err(frame_result.error());
    }

    const FrameId frame_index = frame_result.value();

    // latch_ is NOT held here — invariant L1. The frame cannot be evicted or
    // repurposed underneath us because fetchInternal already pinned it.
    frames_[frame_index].latch.lock_shared();

    return Result<ReadPageGuard>::ok(
        ReadPageGuard(this, frame_index, page_id, &frames_[frame_index].page));
}

Result<WritePageGuard> BufferPoolManager::fetchWrite(LogicalPageId page_id) {
    auto frame_result = fetchInternal(page_id);
    if (frame_result.isErr()) {
        return Result<WritePageGuard>::err(frame_result.error());
    }

    const FrameId frame_index = frame_result.value();
    frames_[frame_index].latch.lock();

    return Result<WritePageGuard>::ok(
        WritePageGuard(this, frame_index, page_id,
                       &frames_[frame_index].page, &frames_[frame_index].is_dirty));
}

Result<WritePageGuard> BufferPoolManager::newPage() {
    // Off-latch: allocate() takes the directory's own lock and touches disk.
    auto allocated_result = page_directory_.allocate();
    if (allocated_result.isErr()) {
        return Result<WritePageGuard>::err(allocated_result.error());
    }
    const AllocatedPage allocated = allocated_result.value();

    {
        // Reserve exactly as the miss path does. A freshly allocated id cannot
        // already be present, in page_table_ or in loading_.
        std::lock_guard<std::mutex> lock(latch_);
        loading_.insert(allocated.page_id);
        stats_.misses += 1;
    }

    // zero_fill: the directory RESERVED this location but wrote nothing there,
    // so reading it would fail with InvalidPageNumber (past EOF).
    auto frame_result = loadIntoFrame(allocated.page_id, allocated.location,
                                      /*zero_fill=*/true);
    if (frame_result.isErr()) {
        return Result<WritePageGuard>::err(frame_result.error());
    }

    const FrameId frame_index = frame_result.value();
    frames_[frame_index].latch.lock();

    return Result<WritePageGuard>::ok(
        WritePageGuard(this, frame_index, allocated.page_id,
                       &frames_[frame_index].page, &frames_[frame_index].is_dirty));
}

Result<WritePageGuard> BufferPoolManager::newPage(const std::string& file_name) {
    // Off-latch: allocateInFile() takes the directory's own lock and touches disk.
    auto allocated_result = page_directory_.allocateInFile(file_name);
    if (allocated_result.isErr()) {
        return Result<WritePageGuard>::err(allocated_result.error());
    }
    const AllocatedPage allocated = allocated_result.value();

    {
        // Reserve exactly as the miss path does. A freshly allocated id cannot
        // already be present, in page_table_ or in loading_.
        std::lock_guard<std::mutex> lock(latch_);
        loading_.insert(allocated.page_id);
        stats_.misses += 1;
    }

    // zero_fill: the directory RESERVED this location but wrote nothing there,
    // so reading it would fail with InvalidPageNumber (past EOF).
    auto frame_result = loadIntoFrame(allocated.page_id, allocated.location,
                                      /*zero_fill=*/true);
    if (frame_result.isErr()) {
        return Result<WritePageGuard>::err(frame_result.error());
    }

    const FrameId frame_index = frame_result.value();
    frames_[frame_index].latch.lock();

    return Result<WritePageGuard>::ok(
        WritePageGuard(this, frame_index, allocated.page_id,
                       &frames_[frame_index].page, &frames_[frame_index].is_dirty));
}

Result<void> BufferPoolManager::flushPage(LogicalPageId page_id) {
    FrameId frame_index = INVALID_FRAME_ID;
    {
        std::lock_guard<std::mutex> lock(latch_);
        auto it = page_table_.find(page_id);
        if (it == page_table_.end()) {
            return Result<void>::ok(); // not resident is not an error
        }
        frame_index = it->second;
    }
    return flushFrame(frame_index, /*blocking=*/true);
}

Result<void> BufferPoolManager::flushAll() {
    for (FrameId frame_index = 0; frame_index < pool_size_; ++frame_index) {
        auto result = flushFrame(frame_index, /*blocking=*/true);
        if (result.isErr()) {
            return result;
        }
    }

    auto directory_result = page_directory_.flush();
    if (directory_result.isErr()) {
        return directory_result;
    }
    return disk_manager_.flushAll();
}

BufferPoolStats BufferPoolManager::stats() const {
    std::lock_guard<std::mutex> lock(latch_);
    return stats_;
}

std::optional<Error> BufferPoolManager::lastFlushError() const {
    std::lock_guard<std::mutex> lock(flush_error_mutex_);
    return last_flush_error_;
}

// ─── Guard callbacks ──────────────────────────────────────────────────────────

void BufferPoolManager::releaseRead(FrameId frame_index) {
    // Order is load-bearing (invariant L1): drop the content latch first, and
    // only then take latch_ for the pin count. Doing it the other way round is
    // exactly the deadlock this design is most prone to.
    frames_[frame_index].latch.unlock_shared();
    unpinFrame(frame_index);
}

void BufferPoolManager::releaseWrite(FrameId frame_index) {
    frames_[frame_index].latch.unlock();
    unpinFrame(frame_index);
}

void BufferPoolManager::unpinFrame(FrameId frame_index) {
    std::lock_guard<std::mutex> lock(latch_);
    Frame& frame = frames_[frame_index];
    if (frame.pin_count > 0) { // clamp rather than underflow
        frame.pin_count -= 1;
    }
}

// ─── Fetch path ───────────────────────────────────────────────────────────────

Result<FrameId> BufferPoolManager::fetchInternal(LogicalPageId page_id) {
    {
        std::unique_lock<std::mutex> lock(latch_);
        while (true) {
            // ── Hit ───────────────────────────────────────────────────────────
            if (auto it = page_table_.find(page_id); it != page_table_.end()) {
                const FrameId frame_index = it->second;
                Frame&        frame       = frames_[frame_index];
                // Pin BEFORE releasing latch_, so the frame cannot be evicted
                // in the window before the caller takes its content latch.
                frame.pin_count += 1;
                frame.reference_bit = true;
                stats_.hits += 1;
                return Result<FrameId>::ok(frame_index);
            }

            // ── Someone else is already loading this exact page ────────────────
            if (loading_.find(page_id) != loading_.end()) {
                load_cv_.wait(lock);
                continue; // re-check: the wake may be spurious, or the load may
                          // have failed and left nothing behind
            }

            // ── We are the loader ─────────────────────────────────────────────
            loading_.insert(page_id);
            stats_.misses += 1;
            break;
        }
    }

    // resolve() may hit the disk, so it runs outside latch_. Our reservation
    // guarantees no other thread can install this page while we are out here.
    auto resolved = page_directory_.resolve(page_id);
    if (resolved.isErr()) {
        {
            std::lock_guard<std::mutex> lock(latch_);
            loading_.erase(page_id);
        }
        load_cv_.notify_all();
        return Result<FrameId>::err(resolved.error());
    }

    return loadIntoFrame(page_id, resolved.value(), /*zero_fill=*/false);
}

Result<FrameId> BufferPoolManager::loadIntoFrame(LogicalPageId           page_id,
                                                 const PhysicalLocation& location,
                                                 bool                    zero_fill) {
    FrameId          frame_index      = INVALID_FRAME_ID;
    bool             writeback_needed = false;
    PhysicalLocation old_location{};

    {
        // ── Claim a victim and DETACH it, under latch_ ─────────────────────────
        std::lock_guard<std::mutex> lock(latch_);

        auto victim = findVictim();
        if (victim.isErr()) {
            loading_.erase(page_id);
            load_cv_.notify_all();
            return Result<FrameId>::err(victim.error());
        }

        frame_index  = victim.value();
        Frame& frame = frames_[frame_index];

        if (frame.valid) {
            page_table_.erase(frame.logical_page_id); // unreachable from now on
            writeback_needed = frame.is_dirty.load(std::memory_order_relaxed);
            old_location     = frame.location;        // copied: needed off-latch
            stats_.evictions += 1;
        }

        frame.valid           = false;
        frame.logical_page_id = INVALID_LOGICAL_PAGE_ID;
        frame.pin_count       = 1; // OUR pin; blocks any other claimant
        frame.reference_bit   = false; // only the hit path earns a second chance
        frame.is_dirty.store(false, std::memory_order_relaxed);
    }

    // ── Disk I/O with NO locks held ───────────────────────────────────────────
    //
    // Touching frame.page without holding frame.latch looks wrong, and is safe
    // ONLY here: the frame is absent from page_table_ (so no fetch can find it),
    // pinned (so findVictim skips it), and invalid (so the flusher skips it).
    // The loader has exclusive access by construction.
    Frame& frame = frames_[frame_index];

    if (writeback_needed) {
        auto written =
            disk_manager_.writePage(old_location.file_path, old_location.page_id, frame.page);
        if (written.isErr()) {
            return abortLoad(page_id, frame_index, written.error());
        }
        std::lock_guard<std::mutex> lock(latch_);
        stats_.dirty_writebacks += 1;
    }

    if (zero_fill) {
        frame.page = Page{};
    } else {
        auto read = disk_manager_.readPage(location.file_path, location.page_id);
        if (read.isErr()) {
            return abortLoad(page_id, frame_index, read.error());
        }
        frame.page = read.take();
    }

    {
        // ── Publish ───────────────────────────────────────────────────────────
        std::lock_guard<std::mutex> lock(latch_);
        frame.logical_page_id = page_id;
        frame.location        = location;
        frame.valid           = true;
        // A brand-new page is installed dirty so its zero page is written back
        // even if the caller never calls mutablePage().
        frame.is_dirty.store(zero_fill, std::memory_order_relaxed);
        page_table_[page_id] = frame_index;
        loading_.erase(page_id);
    }
    load_cv_.notify_all();

    return Result<FrameId>::ok(frame_index); // pin_count == 1 belongs to the caller
}

Result<FrameId> BufferPoolManager::abortLoad(LogicalPageId page_id,
                                             FrameId       frame_index,
                                             Error         error) {
    {
        std::lock_guard<std::mutex> lock(latch_);
        Frame& frame    = frames_[frame_index];
        frame.pin_count = 0;
        frame.valid     = false;
        frame.is_dirty.store(false, std::memory_order_relaxed);
        free_list_.push_back(frame_index);
        loading_.erase(page_id);
    }
    // Waiters wake to find neither a page-table entry nor a reservation, so one
    // of them becomes the new loader and retries. On a persistently failing page
    // that costs each waiter one failed read — wasteful but correct.
    load_cv_.notify_all();
    return Result<FrameId>::err(std::move(error));
}

// ─── Clock replacement ────────────────────────────────────────────────────────

// PRECONDITION: latch_ is held by the caller.
// POSTCONDITION on success: the returned frame has pin_count == 0 and is not on
// the free list.
Result<FrameId> BufferPoolManager::findVictim() {
    // 1. Free frames first. Because the clock never runs while a frame is free,
    //    it can never hand out a frame that is also on the free list.
    if (!free_list_.empty()) {
        const FrameId frame_index = free_list_.back();
        free_list_.pop_back();
        return Result<FrameId>::ok(frame_index);
    }

    // 2. Clock sweep with second chance. Two full sweeps: the first clears
    //    reference bits, the second can then evict what it cleared.
    const std::size_t sweep_limit = 2 * pool_size_;
    for (std::size_t step = 0; step < sweep_limit; ++step) {
        const FrameId frame_index = clock_hand_;
        clock_hand_ = static_cast<FrameId>((clock_hand_ + 1) % pool_size_);

        Frame& frame = frames_[frame_index];
        if (frame.pin_count > 0) {
            continue; // in use — never evict
        }
        if (frame.reference_bit) {
            frame.reference_bit = false; // second chance
            continue;
        }
        return Result<FrameId>::ok(frame_index);
    }

    // 3. Fallback sweep ignoring reference bits. This is what makes the function
    //    EXACT: if any frame has pin_count == 0 right now (and we hold latch_,
    //    so nothing can change), we WILL return it. Without this, a page
    //    re-touched between the two sweeps above can dodge eviction forever and
    //    produce a spurious BufferPoolFull while free capacity exists.
    for (std::size_t step = 0; step < pool_size_; ++step) {
        const FrameId frame_index = clock_hand_;
        clock_hand_ = static_cast<FrameId>((clock_hand_ + 1) % pool_size_);
        if (frames_[frame_index].pin_count == 0) {
            return Result<FrameId>::ok(frame_index);
        }
    }

    // 4. Genuinely every frame is pinned.
    //
    // We return an error rather than blocking. Blocking here would deadlock any
    // caller doing latch crabbing — holding a parent page while fetching a
    // child — which is the whole reason a B+tree wants this pool.
    std::ostringstream msg;
    msg << "All " << pool_size_ << " frames are pinned; cannot evict";
    return Result<FrameId>::err(Error::bufferPoolFull(msg.str()));
}

// ─── Flushing ─────────────────────────────────────────────────────────────────

// blocking == false -> try_lock_shared, skip write-latched frames (flusher).
// blocking == true  -> lock_shared, wait for the writer (flushPage/flushAll).
Result<void> BufferPoolManager::flushFrame(FrameId frame_index, bool blocking) {
    Frame&           frame = frames_[frame_index];
    PhysicalLocation location;

    {
        // Pin it so it cannot be evicted while we are outside latch_.
        //
        // This pin is ESSENTIAL. Without it, between releasing latch_ and taking
        // the frame latch, another thread could evict this frame and load a
        // different page into it — and we would then write THAT page's bytes to
        // the OLD page's disk location. Silent corruption.
        std::lock_guard<std::mutex> lock(latch_);
        if (!frame.valid || !frame.is_dirty.load(std::memory_order_relaxed)) {
            return Result<void>::ok(); // clean, free, or mid-load
        }
        frame.pin_count += 1;
        location = frame.location;
    }

    // ── latch_ released. Only now do we touch the frame latch (invariant L1). ─
    if (blocking) {
        frame.latch.lock_shared();
    } else if (!frame.latch.try_lock_shared()) {
        // A writer owns it. It is about to be re-dirtied anyway, so skipping is
        // strictly better than stalling the flusher behind a user thread.
        unpinFrame(frame_index);
        return Result<void>::ok();
    }

    // Snapshot the content AND clear the dirty flag while STILL holding the
    // shared latch. Clearing it after unlocking would drop an update from a
    // writer that slipped in between.
    Page snapshot = frame.page;
    frame.is_dirty.store(false, std::memory_order_relaxed);
    frame.latch.unlock_shared();

    // The disk write happens with no locks held. A concurrent writer may
    // re-dirty the frame meanwhile, which just means it is flushed again next
    // cycle.
    auto written = disk_manager_.writePage(location.file_path, location.page_id, snapshot);
    if (written.isErr()) {
        // Never lose the page: a transient I/O error must not silently discard
        // it. Put the dirty bit back so a later cycle retries.
        frame.is_dirty.store(true, std::memory_order_relaxed);
        recordFlushError(written.error());
        unpinFrame(frame_index);
        return written;
    }

    unpinFrame(frame_index);
    return Result<void>::ok();
}

void BufferPoolManager::flushDirtyFrames() {
    for (FrameId frame_index = 0; frame_index < pool_size_; ++frame_index) {
        if (stop_.load(std::memory_order_acquire)) {
            return; // bail out fast on shutdown
        }
        (void)flushFrame(frame_index, /*blocking=*/false); // errors recorded inside
    }

    std::lock_guard<std::mutex> lock(latch_);
    stats_.flush_cycles += 1;
}

void BufferPoolManager::flusherLoop() {
    std::unique_lock<std::mutex> lock(flush_mutex_);
    while (!stop_.load(std::memory_order_acquire)) {
        // wait_for returns false on timeout, and that IS our periodic tick. It
        // returns true only when stop_ was set, which gives a shutdown latency
        // of ~0 instead of up to a full interval — the reason this is a condvar
        // and not a sleep loop.
        if (flush_cv_.wait_for(lock, flush_interval_, [this] {
                return stop_.load(std::memory_order_acquire);
            })) {
            break;
        }

        lock.unlock(); // never hold flush_mutex_ across the scan
        flushDirtyFrames();
        lock.lock();
    }
}

void BufferPoolManager::recordFlushError(const Error& error) {
    {
        std::lock_guard<std::mutex> lock(flush_error_mutex_);
        last_flush_error_ = error;
    }
    std::lock_guard<std::mutex> lock(latch_);
    stats_.flush_errors += 1;
}

} // namespace storage
