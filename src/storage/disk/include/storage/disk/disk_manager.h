// src/storage/disk/include/storage/disk/disk_manager.h
#pragma once

#include "storage/common/page.h"
#include "storage/common/result.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>

namespace storage {

class DiskManager {
public:
    DiskManager()  = default;
    ~DiskManager();

    // Non-copyable — file handles can't be shared safely
    DiskManager(const DiskManager&)            = delete;
    DiskManager& operator=(const DiskManager&) = delete;

    // Movable
    DiskManager(DiskManager&&)            = default;
    DiskManager& operator=(DiskManager&&) = default;

    // Reads one page from the given file at the offset derived from page_id.
    // Returns a fully populated Page on success, or an Error on failure.
    Result<Page> readPage(const std::filesystem::path& file_path, PageId page_id);

    // Writes one page to the given file at the offset derived from page_id.
    // Creates the file if it doesn't exist. Extends the file if necessary.
    Result<void> writePage(const std::filesystem::path& file_path,
                           PageId                        page_id,
                           const Page&                   page);

    // Explicitly close a specific file handle (flushes and removes from cache).
    Result<void> closeFile(const std::filesystem::path& file_path);

    // Flush all open file handles to disk.
    Result<void> flushAll();

private:
    // Retrieves (or opens) a read/write file stream for the given path.
    // Creates the file if it does not exist.
    Result<std::fstream*> getOrOpenFile(const std::filesystem::path& file_path);

    std::unordered_map<std::string, std::fstream> file_handles_;
    std::mutex                                     mutex_;
};

} // namespace storage