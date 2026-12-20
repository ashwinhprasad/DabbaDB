#include "transaction/lock_manager.h"

namespace transaction {
using storage::Error;
using storage::Result;

bool LockManager::compatible(LockMode a, LockMode b) {
    // IS IX S SIX X
    static constexpr bool matrix[5][5] = {
        {true, true, true, true, false},
        {true, true, false, false, false},
        {true, false, true, false, false},
        {true, false, false, false, false},
        {false, false, false, false, false},
    };
    return matrix[static_cast<int>(a)][static_cast<int>(b)];
}

LockMode LockManager::combine(LockMode a, LockMode b) {
    if (a == b) return a;
    if (a == LockMode::X || b == LockMode::X) return LockMode::X;
    if (a == LockMode::IS) return b;
    if (b == LockMode::IS) return a;
    return LockMode::SIX;
}

bool LockManager::canGrant(const Queue& queue, TransactionId id, LockMode mode) {
    for (const auto& [owner, held] : queue.granted) {
        if (owner != id && !compatible(held, mode)) return false;
    }
    return true;
}

bool LockManager::hierarchyValid(TransactionId id, Resource resource, LockMode mode) const {
    if (resource.kind != Resource::Kind::Row) return true;
    if (mode != LockMode::S && mode != LockMode::X) return false;
    auto table = queues_.find(Resource::tableLock(resource.table));
    if (table == queues_.end()) return false;
    auto held = table->second.granted.find(id);
    if (held == table->second.granted.end()) return false;
    return mode == LockMode::S || held->second == LockMode::IX ||
           held->second == LockMode::SIX || held->second == LockMode::X;
}

Result<void> LockManager::acquire(TransactionId id, Resource resource, LockMode mode,
                                  std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    if (cancelled_.contains(id)) return Result<void>::err(Error::transactionAborted("Transaction cancelled"));
    if (!hierarchyValid(id, resource, mode)) {
        return Result<void>::err(Error::internal("Row lock requires a compatible table intention lock"));
    }
    auto& queue = queues_[resource];
    if (auto held = queue.granted.find(id); held != queue.granted.end()) {
        mode = combine(held->second, mode);
        if (mode == held->second) return Result<void>::ok();
    }
    auto request = queue.waiting.insert(queue.waiting.end(), Request{id, mode});
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto ready = [&] {
        return cancelled_.contains(id) ||
               (request == queue.waiting.begin() && canGrant(queue, id, mode));
    };
    bool granted = changed_.wait_until(lock, deadline, ready);
    const bool cancelled = cancelled_.contains(id);
    queue.waiting.erase(request);
    if (granted && !cancelled) queue.granted[id] = mode;
    changed_.notify_all();
    if (queue.granted.empty() && queue.waiting.empty()) queues_.erase(resource);
    if (cancelled) return Result<void>::err(Error::transactionAborted("Transaction cancelled"));
    if (!granted) return Result<void>::err(Error::lockTimeout("Timed out waiting for a transaction lock"));
    return Result<void>::ok();
}

bool LockManager::tryAcquire(TransactionId id, Resource resource, LockMode mode) {
    std::lock_guard lock(mutex_);
    if (cancelled_.contains(id) || !hierarchyValid(id, resource, mode)) return false;
    auto& queue = queues_[resource];
    if (auto held = queue.granted.find(id); held != queue.granted.end()) {
        mode = combine(held->second, mode);
        if (held->second == mode) return true;
    }
    if (!queue.waiting.empty() || !canGrant(queue, id, mode)) return false;
    queue.granted[id] = mode;
    return true;
}

void LockManager::cancel(TransactionId id) {
    std::lock_guard lock(mutex_);
    cancelled_.insert(id);
    changed_.notify_all();
}

void LockManager::releaseAll(TransactionId id) {
    std::lock_guard lock(mutex_);
    // The transaction's execution gate must have been acquired before releasing.
    // Consequently its cancelled wait has already left the queue.
    for (auto it = queues_.begin(); it != queues_.end();) {
        it->second.granted.erase(id);
        if (it->second.granted.empty() && it->second.waiting.empty()) it = queues_.erase(it);
        else ++it;
    }
    cancelled_.erase(id);
    changed_.notify_all();
}

std::vector<LockManager::Wait> LockManager::waits() const {
    std::lock_guard lock(mutex_);
    std::vector<Wait> result;
    for (const auto& [resource, queue] : queues_) {
        for (auto request = queue.waiting.begin(); request != queue.waiting.end(); ++request) {
            for (const auto& [owner, mode] : queue.granted) {
                if (owner != request->id && !compatible(mode, request->mode))
                    result.push_back({request->id, owner, resource});
            }
            for (auto earlier = queue.waiting.begin(); earlier != request; ++earlier)
                if (earlier->id != request->id) result.push_back({request->id, earlier->id, resource});
        }
    }
    return result;
}

std::size_t LockManager::lockCount(TransactionId id) const {
    std::lock_guard lock(mutex_);
    std::size_t count = 0;
    for (const auto& [resource, queue] : queues_) count += queue.granted.contains(id);
    return count;
}
} // namespace transaction
