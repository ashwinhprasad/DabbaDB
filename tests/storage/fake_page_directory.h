// tests/storage/fake_page_directory.h
#pragma once

#include "storage/page_directory/page_directory.h"

#include <atomic>
#include <filesystem>
#include <mutex>

namespace storage {

// A minimal in-memory PageDirectory for buffer-pool tests: every logical page
// maps to the same file at the identical physical page number.
//
// It exists mainly for fault injection — ArrayPageDirectory has no way to make
// resolve() fail on demand, so the buffer pool's load-failure recovery path
// would otherwise be unreachable from a test.
//
// Like the real thing, allocate() RESERVES a location without materialising it,
// so the buffer pool still has to zero-fill new pages rather than read them.
class FakePageDirectory final : public PageDirectory {
public:
    explicit FakePageDirectory(std::filesystem::path file_path)
        : file_path_(std::move(file_path)) {}

    Result<AllocatedPage> allocate() override {
        std::lock_guard<std::mutex> lock(mutex_);
        AllocatedPage allocated;
        allocated.page_id  = next_page_id_;
        allocated.location = PhysicalLocation{file_path_, static_cast<PageId>(next_page_id_)};
        next_page_id_ += 1;
        return Result<AllocatedPage>::ok(std::move(allocated));
    }

    Result<AllocatedPage> allocateInFile(const std::string& /*file_name*/) override {
        // For testing purposes, just delegate to allocate(). This fake doesn't
        // support multiple files - all pages go to the same test file.
        return allocate();
    }

    Result<PhysicalLocation> resolve(LogicalPageId logical_page_id) override {
        if (fail_next_resolve_.exchange(false)) {
            return Result<PhysicalLocation>::err(
                Error::readFailed("injected resolve failure"));
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (logical_page_id >= next_page_id_) {
            return Result<PhysicalLocation>::err(
                Error::invalidLogicalPageId("Logical page "
                                            + std::to_string(logical_page_id)
                                            + " was never allocated"));
        }
        return Result<PhysicalLocation>::ok(
            PhysicalLocation{file_path_, static_cast<PageId>(logical_page_id)});
    }

    Result<void> flush() override { return Result<void>::ok(); }

    LogicalPageId pageCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return next_page_id_;
    }

    // Makes exactly the next resolve() call fail, then re-arms to succeed.
    void failNextResolve() { fail_next_resolve_.store(true); }

private:
    std::filesystem::path file_path_;
    mutable std::mutex    mutex_;
    LogicalPageId         next_page_id_{0};
    std::atomic<bool>     fail_next_resolve_{false};
};

} // namespace storage
