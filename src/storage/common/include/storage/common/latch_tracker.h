// src/storage/common/include/storage/common/latch_tracker.h
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace storage::latch_tracker {

// Per-thread count of buffer-pool page latches currently held (every live
// ReadPageGuard / WritePageGuard counts one). It exists to enforce one rule:
//
//   NEVER block on a logical (row/table) lock while holding a page latch.
//
// Latches are not in the lock manager's waits-for graph, so "latch holder waits
// for lock holder, who waits for the latch" is a deadlock nobody can see.
// LockManager::acquire() -- the only call that can wait -- calls
// checkNoLatchHeld(). tryAcquire() never waits and is exempt.
inline thread_local int depth = 0;

inline void latchAcquired() { ++depth; }
inline void latchReleased() { if (depth > 0) --depth; }
inline int  latchesHeld()   { return depth; }

// Number of violations seen since the last reset, across all threads.
inline std::atomic<uint64_t>& violationCount() {
    static std::atomic<uint64_t> count{0};
    return count;
}

// Debug builds abort on a violation, so a test run cannot pass with one. Tests
// that provoke a violation on purpose turn this off and inspect violationCount().
inline std::atomic<bool>& abortOnViolation() {
#ifdef NDEBUG
    static std::atomic<bool> abort_flag{false};
#else
    static std::atomic<bool> abort_flag{true};
#endif
    return abort_flag;
}

inline void checkNoLatchHeld(const char* what) {
    if (depth == 0) return;
    violationCount().fetch_add(1, std::memory_order_relaxed);
    if (abortOnViolation().load(std::memory_order_relaxed)) {
        std::fprintf(stderr, "LATCH DISCIPLINE VIOLATION: %s while holding %d page latch(es)\n",
                     what, depth);
        std::abort();
    }
}

} // namespace storage::latch_tracker
