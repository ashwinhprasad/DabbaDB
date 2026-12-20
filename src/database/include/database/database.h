// src/database/include/database/database.h
#pragma once

#include "catalog/system_catalog.h"
#include "database/query_result.h"
#include "execution/execution_context.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/result.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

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
// THREAD SAFETY: every public method takes an internal lock, so statements from any
// number of threads run strictly one at a time. That is a requirement, not a
// convenience: only one ExecutionContext may exist per database and it is not
// thread-safe (see execution_context.h), and there are no transactions yet.
class Database {
public:
    struct Options {
        std::filesystem::path data_dir;
        std::size_t           pool_frames = 128;

        // A SELECT with more rows than this is cut off; QueryResult::truncated says so.
        std::size_t max_result_rows = 5000;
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
    QueryOutcome execute(std::string_view sql);

    // Every table with its columns, in catalog order.
    storage::Result<std::vector<catalog::TableInfo>> describeTables();

    const Options& options() const { return options_; }

private:
    explicit Database(Options options) : options_(std::move(options)) {}

    storage::Result<void> openFiles();
    QueryOutcome          run(std::string_view sql);

    Options    options_;
    std::mutex mutex_;

    // Held for the life of the Database: a second process opening the same data_dir
    // would corrupt it, so open() refuses if the lock is taken. -1 when not held.
    int lock_fd_ = -1;

    // Declaration order is construction order; destruction runs in reverse: context
    // before catalog before buffer pool before directory before disk manager.
    std::unique_ptr<storage::DiskManager>        dm_;
    std::unique_ptr<storage::ArrayPageDirectory> directory_;
    std::unique_ptr<storage::BufferPoolManager>  bpm_;
    std::unique_ptr<catalog::SystemCatalog>      catalog_;
    std::unique_ptr<execution::ExecutionContext> context_;
};

} // namespace db
