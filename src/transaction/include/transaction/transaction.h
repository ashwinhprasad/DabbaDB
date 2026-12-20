#pragma once

#include "transaction/lock_manager.h"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <vector>

namespace transaction {

enum class State { Active, Committing, Committed, Aborting, Aborted };
const char* stateName(State state);

// Physical ROW before-images, never whole-page images: unrelated transactions
// may modify neighbouring slots on the same page. Recorded before mutation.
struct UndoRecord {
    uint32_t table = 0;
    uint32_t page = 0;
    uint16_t slot = 0;
    uint16_t offset = 0;
    uint16_t length = 0;
    uint64_t statement = 0;
    bool inserted = false;
    std::vector<std::byte> bytes;
};

class UndoLog {
public:
    UndoLog(std::size_t threshold, std::filesystem::path path);
    ~UndoLog();
    storage::Result<void> append(UndoRecord record);
    storage::Result<void> rollback(const std::function<storage::Result<void>(const UndoRecord&)>& apply);
    void clear();
    std::size_t size() const { return count_; }
    bool spilled() const { return file_.is_open(); }
    const std::filesystem::path& path() const { return path_; }
private:
    storage::Result<void> write(const UndoRecord& record);
    std::size_t threshold_, memory_bytes_ = 0, count_ = 0;
    std::filesystem::path path_;
    std::vector<UndoRecord> memory_;
    std::fstream file_;
    uint64_t end_ = 0;
};

class Transaction {
public:
    Transaction(TransactionId id, LockManager& locks, std::chrono::milliseconds timeout,
                std::size_t undo_threshold, std::filesystem::path undo_path)
        : id(id), locks(locks), timeout(timeout), undo(undo_threshold, std::move(undo_path)) {}
    storage::Result<void> lock(Resource resource, LockMode mode) {
        if (state != State::Active || cancelled) return storage::Result<void>::err(
            storage::Error::transactionAborted("Transaction is not active"));
        return locks.acquire(id, resource, mode, timeout);
    }
    storage::Result<void> record(UndoRecord record) {
        if (cancelled) return storage::Result<void>::err(storage::Error::transactionAborted("Transaction cancelled"));
        record.statement = statement;
        return undo.append(std::move(record));
    }
    const TransactionId id;
    LockManager& locks;
    const std::chrono::milliseconds timeout;
    std::atomic<State> state{State::Active};
    std::atomic<bool> cancelled{false};
    // One statement/finalizer at a time per transaction. Cancellation never
    // needs this mutex, so ROLLBACK can interrupt a blocked statement.
    std::mutex execution;
    uint64_t statement = 0;
    UndoLog undo;
};

} // namespace transaction
