// src/execution/include/execution/run_file.h
#pragma once

#include "access_method/schema/schema.h"
#include "execution/tuple.h"
#include "storage/common/result.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace execution {

// Owns a file on disk and deletes it when destroyed, so a spill file cannot outlive
// the operator that made it on any path -- early return, error, or an executor that
// is dropped before it is drained. Move-only. A default-constructed TempFile owns
// nothing.
//
// Construct it BEFORE the file is created, so a half-written file is still removed.
class TempFile {
public:
    TempFile() = default;
    explicit TempFile(std::filesystem::path path) : path_(std::move(path)) {}
    ~TempFile() { remove(); }

    TempFile(const TempFile&)            = delete;
    TempFile& operator=(const TempFile&) = delete;

    TempFile(TempFile&& other) noexcept : path_(std::move(other.path_)) { other.path_.clear(); }
    TempFile& operator=(TempFile&& other) noexcept {
        if (this != &other) {
            remove();
            path_ = std::move(other.path_);
            other.path_.clear();
        }
        return *this;
    }

    const std::filesystem::path& path() const { return path_; }

    // Deletes the file now. Idempotent; never throws.
    void remove();

private:
    std::filesystem::path path_;
};

// Appends tuples to a run file.
//
// Record format (host byte order; these files never leave the process):
//   [u32 row_len][u32 rid.page_id][u16 rid.slot_num][row_len bytes of Row::serialize]
class RunWriter {
public:
    RunWriter() = default;

    // Creates (truncating) the file at `path`. `schema` must outlive the writer.
    static storage::Result<RunWriter> create(const std::filesystem::path&  path,
                                             const access_method::Schema& schema);

    storage::Result<void> append(const Tuple& tuple);

    // Flushes and closes, reporting any buffered write error. Must be called
    // before the file is read.
    storage::Result<void> finish();

private:
    std::ofstream                out_;
    const access_method::Schema* schema_ = nullptr;
    std::vector<std::byte>       buffer_;
};

// Reads tuples back in the order they were appended.
class RunReader {
public:
    RunReader() = default;

    // `schema` must outlive the reader.
    static storage::Result<RunReader> open(const std::filesystem::path&  path,
                                           const access_method::Schema& schema);

    // ok(false) at a clean end of file; ReadFailed on a truncated record.
    storage::Result<bool> next(Tuple* out);

    void close() { in_.close(); }

private:
    std::ifstream                in_;
    const access_method::Schema* schema_ = nullptr;
    std::vector<std::byte>       buffer_;
};

} // namespace execution
