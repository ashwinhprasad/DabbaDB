#pragma once

#include "transaction/transaction.h"

namespace transaction {
class TransactionManager {
public:
    TransactionManager(LockManager& locks, std::filesystem::path temp_dir,
                       std::chrono::milliseconds timeout = std::chrono::seconds(5),
                       std::size_t undo_threshold = 8 * 1024 * 1024);
    std::shared_ptr<Transaction> begin();
    std::shared_ptr<Transaction> find(TransactionId id) const;
    // Caller owns transaction.execution for finish/abort.
    void commit(Transaction& transaction);
    storage::Result<void> abort(Transaction& transaction,
        const std::function<storage::Result<void>(const UndoRecord&)>& apply);
    void cancel(Transaction& transaction);
    std::vector<std::shared_ptr<Transaction>> active() const;
private:
    void forget(TransactionId id);
    LockManager& locks_;
    std::filesystem::path temp_dir_;
    std::chrono::milliseconds timeout_;
    std::size_t undo_threshold_;
    mutable std::mutex mutex_;
    std::map<TransactionId, std::shared_ptr<Transaction>> sessions_;
};
} // namespace transaction
