#pragma once

#include "storage/common/result.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <map>
#include <mutex>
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
class LockManager {
public:
    static bool compatible(LockMode a, LockMode b);
    storage::Result<void> acquire(TransactionId id, Resource resource, LockMode mode,
                                std::chrono::milliseconds timeout);
    bool tryAcquire(TransactionId id, Resource resource, LockMode mode);
    void cancel(TransactionId id);
    void releaseAll(TransactionId id);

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
