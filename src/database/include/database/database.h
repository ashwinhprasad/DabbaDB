// src/database/include/database/database.h
#pragma once

#include "catalog/system_catalog.h"
#include "database/query_result.h"
#include "execution/execution_context.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/result.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"
#include "transaction/transaction_manager.h"
#include "transaction/deadlock_detector.h"
#include "parser/ast.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace db {

// One open database, and the whole SQL pipeline in front of it:
//
//   parse -> bind -> logical plan -> optimise -> physical plan -> execute
//
// It owns the disk manager, page directory, buffer pool, catalog and execution context,
// so they are torn down in the right order.
//
// THREAD SAFETY: transactions execute concurrently. Each transaction serializes
// its own statements; logical locks protect rows and catalog metadata.
class Database {
public:
    struct Options {
        std::filesystem::path data_dir;
        std::size_t           pool_frames = 128;

        // A SELECT with more rows than this is cut off; QueryResult::truncated says so.
        std::size_t max_result_rows = 5000;
        std::chrono::milliseconds lock_timeout{5000};
        std::size_t undo_memory_threshold = 8 * 1024 * 1024;
    };

    // Reopens the database in options.data_dir, or bootstraps a fresh one if the
    // directory holds none. The directory is created if needed. Fails if another
    // process already has the directory open.
    static storage::Result<std::unique_ptr<Database>> open(Options options);

    // Flushes every dirty page, then closes.
    ~Database();

    Database(const Database&)            = delete;
    Database& operator=(const Database&) = delete;

    // Runs exactly one statement. Never throws: a failure of any kind comes back as a
    // QueryError. Data-changing statements are flushed to disk before this returns.
    QueryOutcome execute(std::string_view sql, transaction::TransactionId transaction_id = 0);

    // Every table with its columns, in catalog order.
    storage::Result<std::vector<catalog::TableInfo>> describeTables(transaction::TransactionId transaction_id = 0);
    // Stops admission, interrupts lock waits, then rolls back all live sessions.
    void shutdownTransactions();

    const Options& options() const { return options_; }

private:
    explicit Database(Options options) : options_(std::move(options)) {}

    storage::Result<void> openFiles();
    QueryOutcome          run(const parser::Statement& statement, transaction::Transaction& txn);
    storage::Result<void> rollback(transaction::Transaction& txn);

    Options    options_;
    std::mutex mutex_;
    bool shutting_down_ = false;

    // Held for the life of the Database: a second process opening the same data_dir
    // would corrupt it, so open() refuses if the lock is taken. -1 when not held.
    int lock_fd_ = -1;

    // Declaration order is construction order; destruction runs in reverse: context
    // before catalog before buffer pool before directory before disk manager.
    std::unique_ptr<storage::DiskManager>        dm_;
    std::unique_ptr<storage::ArrayPageDirectory> directory_;
    std::unique_ptr<storage::BufferPoolManager>  bpm_;
    std::unique_ptr<catalog::SystemCatalog>      catalog_;
    std::shared_ptr<execution::HeapCache> heaps_ = std::make_shared<execution::HeapCache>();
    transaction::LockManager locks_;
    std::unique_ptr<transaction::TransactionManager> transactions_;
    std::unique_ptr<transaction::DeadlockDetector> deadlocks_;
};

} // namespace db
