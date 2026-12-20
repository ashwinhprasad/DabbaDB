// playground/backend/src/db_session.h
#pragma once

#include "catalog/system_catalog.h"
#include "execution/execution_context.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/common/result.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace playground {

// The one live database the playground serves: disk manager, page directory,
// buffer pool, catalog and execution context, owned together so they are torn down
// in the right order.
//
// Only ONE ExecutionContext may exist per database (see execution_context.h), so the
// server holds exactly one session and serializes every request on mutex().
// Callers lock it for the whole of a request; nothing in here locks internally.
class DbSession {
public:
    explicit DbSession(std::filesystem::path data_dir);
    ~DbSession();

    DbSession(const DbSession&)            = delete;
    DbSession& operator=(const DbSession&) = delete;

    // Reopens the database in data_dir, or bootstraps a fresh one if it holds none.
    // On failure the session stays unusable (ready() == false) until reset().
    storage::Result<void> open();

    // Throws away every file in data_dir and bootstraps a fresh database.
    storage::Result<void> reset();

    // Writes every dirty page through to disk.
    storage::Result<void> flush();

    std::mutex&        mutex() { return mutex_; }
    bool               ready() const { return context_ != nullptr; }
    const std::string& startupError() const { return startup_error_; }

    // Preconditions: ready().
    catalog::SystemCatalog&     catalog() { return *catalog_; }
    execution::ExecutionContext& context() { return *context_; }

private:
    void teardown();

    std::filesystem::path data_dir_;
    std::mutex            mutex_;
    std::string           startup_error_;

    // Declaration order is destruction order in reverse: context before catalog
    // before buffer pool before directory before disk manager.
    std::unique_ptr<storage::DiskManager>                dm_;
    std::unique_ptr<storage::ArrayPageDirectory>         directory_;
    std::unique_ptr<storage::BufferPoolManager>          bpm_;
    std::unique_ptr<catalog::SystemCatalog>              catalog_;
    std::unique_ptr<execution::ExecutionContext>         context_;
};

} // namespace playground
