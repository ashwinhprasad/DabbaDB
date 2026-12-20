#include "transaction/transaction_manager.h"

namespace transaction {
namespace { std::atomic<TransactionId> next_id{1}; }

TransactionManager::TransactionManager(LockManager& locks, std::filesystem::path temp_dir,
    std::chrono::milliseconds timeout, std::size_t undo_threshold)
    : locks_(locks), temp_dir_(std::move(temp_dir)), timeout_(timeout), undo_threshold_(undo_threshold) {}

std::shared_ptr<Transaction> TransactionManager::begin() {
    const auto id = next_id.fetch_add(1);
    auto session = std::make_shared<Transaction>(id, locks_, timeout_, undo_threshold_,
        temp_dir_ / ("undo_" + std::to_string(id) + ".txn"));
    std::lock_guard lock(mutex_);
    sessions_.emplace(id, session);
    return session;
}

std::shared_ptr<Transaction> TransactionManager::find(TransactionId id) const {
    std::lock_guard lock(mutex_);
    auto found = sessions_.find(id);
    return found == sessions_.end() ? nullptr : found->second;
}
void TransactionManager::forget(TransactionId id) {
    std::lock_guard lock(mutex_);
    sessions_.erase(id);
}
void TransactionManager::commit(Transaction& txn) {
    txn.state = State::Committed;
    txn.undo.clear();
    locks_.releaseAll(txn.id);
    forget(txn.id);
}
void TransactionManager::cancel(Transaction& txn) {
    txn.cancelled = true;
    locks_.cancel(txn.id);
}
storage::Result<void> TransactionManager::abort(Transaction& txn,
    const std::function<storage::Result<void>(const UndoRecord&)>& apply) {
    txn.state = State::Aborting;
    auto result = txn.undo.rollback(apply);
    if (result.isErr()) return result; // keep undo and locks for a retry
    txn.state = State::Aborted;
    locks_.releaseAll(txn.id);
    forget(txn.id);
    return storage::Result<void>::ok();
}
std::vector<std::shared_ptr<Transaction>> TransactionManager::active() const {
    std::lock_guard lock(mutex_);
    std::vector<std::shared_ptr<Transaction>> result;
    for (const auto& [id, session] : sessions_) result.push_back(session);
    return result;
}
} // namespace transaction
