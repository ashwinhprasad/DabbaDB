// src/storage/disk/src/disk_manager.cpp
#include "storage/disk/disk_manager.h"

#include <sstream>
#include <cerrno>
#include <cstring>

namespace storage {

// ─── Destructor ───────────────────────────────────────────────────────────────

DiskManager::~DiskManager() {
    // Best-effort flush on destruction; errors are swallowed here
    // because throwing from a destructor is undefined behaviour.
    for (auto& [path, stream] : file_handles_) {
        if (stream.is_open()) {
            stream.flush();
            stream.close();
        }
    }
}

// ─── Public API ───────────────────────────────────────────────────────────────

Result<Page> DiskManager::readPage(const std::filesystem::path& file_path,
                                   PageId                        page_id) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto stream_result = getOrOpenFile(file_path);
    if (stream_result.isErr()) {
        return Result<Page>::err(stream_result.error());
    }

    std::fstream* stream = stream_result.value();

    // Validate: the requested page must already exist in the file
    stream->seekg(0, std::ios::end);
    if (stream->fail()) {
        return Result<Page>::err(
            Error::seekFailed("Could not seek to end of file: " + file_path.string()));
    }

    const auto file_size      = static_cast<std::size_t>(stream->tellg());
    const std::size_t offset  = static_cast<std::size_t>(page_id) * PAGE_SIZE;

    if (offset + PAGE_SIZE > file_size) {
        std::ostringstream msg;
        msg << "Page " << page_id << " is out of bounds in file '"
            << file_path.string() << "' (file size: " << file_size
            << ", required offset: " << offset << ")";
        return Result<Page>::err(Error::invalidPageNumber(msg.str()));
    }

    stream->seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (stream->fail()) {
        std::ostringstream msg;
        msg << "Failed to seek to page " << page_id
            << " (offset " << offset << ") in '" << file_path.string() << "'";
        return Result<Page>::err(Error::seekFailed(msg.str()));
    }

    Page page;
    stream->read(reinterpret_cast<char*>(page.raw()), PAGE_SIZE);

    if (stream->fail()) {
        std::ostringstream msg;
        msg << "Read failed at page " << page_id << " in '" << file_path.string()
            << "': " << std::strerror(errno);
        return Result<Page>::err(Error::readFailed(msg.str()));
    }

    return Result<Page>::ok(std::move(page));
}

Result<void> DiskManager::writePage(const std::filesystem::path& file_path,
                                    PageId                        page_id,
                                    const Page&                   page) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto stream_result = getOrOpenFile(file_path);
    if (stream_result.isErr()) {
        return Result<void>::err(stream_result.error());
    }

    std::fstream* stream = stream_result.value();

    const std::size_t offset = static_cast<std::size_t>(page_id) * PAGE_SIZE;

    stream->seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    if (stream->fail()) {
        std::ostringstream msg;
        msg << "Failed to seek to page " << page_id
            << " (offset " << offset << ") in '" << file_path.string() << "'";
        return Result<void>::err(Error::seekFailed(msg.str()));
    }

    stream->write(reinterpret_cast<const char*>(page.raw()), PAGE_SIZE);
    if (stream->fail()) {
        std::ostringstream msg;
        msg << "Write failed at page " << page_id << " in '" << file_path.string()
            << "': " << std::strerror(errno);
        return Result<void>::err(Error::writeFailed(msg.str()));
    }

    // Flush immediately to ensure data hits the OS buffer (not just libc).
    // For a real DB you'd batch this and call flush explicitly.
    stream->flush();

    return Result<void>::ok();
}

Result<void> DiskManager::closeFile(const std::filesystem::path& file_path) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = file_handles_.find(file_path.string());
    if (it == file_handles_.end()) {
        return Result<void>::ok(); // nothing to close, not an error
    }

    it->second.flush();
    it->second.close();

    if (it->second.fail()) {
        return Result<void>::err(
            Error::writeFailed("Failed to close file: " + file_path.string()));
    }

    file_handles_.erase(it);
    return Result<void>::ok();
}

Result<void> DiskManager::flushAll() {
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto& [path, stream] : file_handles_) {
        stream.flush();
        if (stream.fail()) {
            return Result<void>::err(
                Error::writeFailed("Failed to flush file: " + path));
        }
    }

    return Result<void>::ok();
}

// ─── Private ──────────────────────────────────────────────────────────────────

Result<std::fstream*> DiskManager::getOrOpenFile(const std::filesystem::path& file_path) {
    const std::string key = file_path.string();

    auto it = file_handles_.find(key);
    if (it != file_handles_.end() && it->second.is_open()) {
        return Result<std::fstream*>::ok(&it->second);
    }

    // Create parent directories if they don't exist
    if (file_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(file_path.parent_path(), ec);
        if (ec) {
            return Result<std::fstream*>::err(
                Error::fileOpenFailed("Failed to create directories for '"
                                      + key + "': " + ec.message()));
        }
    }

    // If file doesn't exist, create it first
    if (!std::filesystem::exists(file_path)) {
        std::ofstream create(file_path, std::ios::binary);
        if (!create) {
            return Result<std::fstream*>::err(
                Error::fileOpenFailed("Failed to create file: " + key));
        }
    }

    // Open for read + write in binary mode without truncating
    std::fstream stream(file_path, std::ios::in | std::ios::out | std::ios::binary);
    if (!stream.is_open()) {
        return Result<std::fstream*>::err(
            Error::fileOpenFailed("Failed to open file '" + key
                                  + "': " + std::strerror(errno)));
    }

    file_handles_[key] = std::move(stream);
    return Result<std::fstream*>::ok(&file_handles_[key]);
}

} // namespace storage