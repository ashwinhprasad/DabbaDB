#pragma once

#include "storage/common/result.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

namespace transaction {

using TransactionId = uint64_t;
enum class LockMode { IS, IX, S, SIX, X };

struct Resource {
    enum class Kind { Catalog, Table, Row };
    Kind kind = Kind::Catalog;
    uint32_t table = 0;
    uint32_t page = 0;
    uint16_t slot = 0;
    auto operator<=>(const Resource&) const = default;
    static Resource catalog() { return {}; }
    static Resource tableLock(uint32_t table) { return {Kind::Table, table}; }
    static Resource row(uint32_t table, uint32_t page, uint16_t slot) {
        return {Kind::Row, table, page, slot};
    }
};

// Logical locks outlive page latches. Never wait here while holding a page latch,
// heap-cache mutex, or heap append mutex. tryAcquire() never waits.
//
// acquire() enforces the latch rule: it calls storage::latch_tracker::checkNoLatchHeld(),
// which aborts in debug builds (and counts a violation in all builds) if the calling
// thread holds a buffer-pool page latch. Under a latch, use tryAcquire() and the
// non-acquiring probes below, then wait only after the latch has been dropped.
class LockManager {
public:
    static bool compatible(LockMode a, LockMode b);
    storage::Result<void> acquire(TransactionId id, Resource resource, LockMode mode,
                                std::chrono::milliseconds timeout);
    bool tryAcquire(TransactionId id, Resource resource, LockMode mode);
    void cancel(TransactionId id);
    void releaseAll(TransactionId id);

    // The mode `id` currently holds on `resource`, if any. Takes nothing.
    std::optional<LockMode> heldMode(TransactionId id, Resource resource) const;

    // Does a transaction other than `id` hold a granted X lock on `resource`? Takes nothing
    // and never waits, so it is safe under a page latch. Queued (ungranted) requests do not
    // count: they have not exposed anything.
    bool heldExclusivelyByOther(TransactionId id, Resource resource) const;

    // The batched form of the above for one data page: the slots of (table, page) on which
    // another transaction holds a granted X lock. One lock-manager round trip per page.
    std::set<uint16_t> slotsExclusivelyHeldByOthers(TransactionId id, uint32_t table,
                                                    uint32_t page) const;

    // Releases one ROW lock before the transaction ends and wakes waiters. This breaks strict
    // two-phase locking for that row, so it is only legal for a row that was never returned
    // to the user and that this transaction did not already hold before the current scan
    // (see SeqScan). Returns false, changing nothing, if `resource` is not a row or `id`
    // does not hold it.
    bool releaseRow(TransactionId id, Resource resource);

    struct Wait { TransactionId waiter; TransactionId holder; Resource resource; };
    std::vector<Wait> waits() const;
    std::size_t lockCount(TransactionId id) const;

private:
    struct Request { TransactionId id; LockMode mode; };
    struct Queue {
        std::map<TransactionId, LockMode> granted;
        std::list<Request> waiting;
    };
    static LockMode combine(LockMode a, LockMode b);
    static bool canGrant(const Queue& queue, TransactionId id, LockMode mode);
    bool hierarchyValid(TransactionId id, Resource resource, LockMode mode) const;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::map<Resource, Queue> queues_;
    std::set<TransactionId> cancelled_;
};

} // namespace transaction
