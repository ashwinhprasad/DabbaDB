// playground/backend/src/db_session.cpp
#include "db_session.h"

namespace playground {

namespace fs = std::filesystem;
using storage::Error;
using storage::Result;

namespace {
constexpr std::size_t POOL_FRAMES = 128;
// No background flusher: the session flushes explicitly after every request, which
// keeps what is on disk deterministic.
constexpr storage::BufferPoolManager::Duration NO_FLUSHER{0};
} // namespace

DbSession::DbSession(fs::path data_dir) : data_dir_(std::move(data_dir)) {}

DbSession::~DbSession() { teardown(); }

void DbSession::teardown() {
    if (bpm_ != nullptr) {
        (void)bpm_->flushAll();
    }
    context_.reset();
    catalog_.reset();
    bpm_.reset();
    directory_.reset();
    dm_.reset();
}

Result<void> DbSession::open() {
    teardown();
    startup_error_.clear();

    auto fail = [this](const Error& error) {
        teardown();
        startup_error_ = error.message;
        return Result<void>::err(error);
    };

    std::error_code ec;
    fs::create_directories(data_dir_, ec);
    if (ec) {
        return fail(Error::fileOpenFailed("Cannot create " + data_dir_.string() + ": " + ec.message()));
    }
    const bool existing = fs::exists(data_dir_ / storage::DIRECTORY_FILE_NAME);

    dm_ = std::make_unique<storage::DiskManager>();
    auto directory_result = storage::ArrayPageDirectory::open(*dm_, data_dir_);
    if (directory_result.isErr()) {
        return fail(directory_result.error());
    }
    directory_ = directory_result.take();
    bpm_       = std::make_unique<storage::BufferPoolManager>(POOL_FRAMES, *dm_, *directory_, NO_FLUSHER);

    auto catalog_result = existing ? catalog::SystemCatalog::open(*bpm_)
                                   : catalog::SystemCatalog::bootstrap(*bpm_, *directory_);
    if (catalog_result.isErr()) {
        return fail(catalog_result.error());
    }
    catalog_ = std::make_unique<catalog::SystemCatalog>(catalog_result.take());
    context_ = std::make_unique<execution::ExecutionContext>(*bpm_, *catalog_);

    auto flush_result = bpm_->flushAll();
    if (flush_result.isErr()) {
        return fail(flush_result.error());
    }
    return Result<void>::ok();
}

Result<void> DbSession::reset() {
    teardown();

    std::error_code ec;
    if (fs::exists(data_dir_, ec)) {
        // Empty the directory rather than removing it: it may be a volume mount point.
        for (const auto& entry : fs::directory_iterator(data_dir_, ec)) {
            fs::remove_all(entry.path(), ec);
            if (ec) {
                startup_error_ = "Cannot remove " + entry.path().string() + ": " + ec.message();
                return Result<void>::err(Error::writeFailed(startup_error_));
            }
        }
    }
    return open();
}

Result<void> DbSession::flush() {
    if (bpm_ == nullptr) {
        return Result<void>::ok();
    }
    return bpm_->flushAll();
}

} // namespace playground
