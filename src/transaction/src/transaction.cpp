#include "transaction/transaction.h"

#include <cstring>

namespace transaction {
using storage::Error;
using storage::Result;

const char* stateName(State state) {
    switch (state) {
        case State::Active: return "active";
        case State::Committing: return "committing";
        case State::Committed: return "committed";
        case State::Aborting: return "aborting";
        case State::Aborted: return "aborted";
    }
    return "unknown";
}

UndoLog::UndoLog(std::size_t threshold, std::filesystem::path path)
    : threshold_(threshold), path_(std::move(path)) {}
UndoLog::~UndoLog() { clear(); }

Result<void> UndoLog::write(const UndoRecord& r) {
    // Fixed-width fields, then bytes, then a length trailer for reverse traversal.
    const uint32_t bytes = static_cast<uint32_t>(r.bytes.size());
    const uint8_t inserted = r.inserted;
    const uint64_t length = 4 + 4 + 2 + 2 + 2 + 8 + 1 + 4 + bytes + 8;
    file_.clear();
    file_.seekp(static_cast<std::streamoff>(end_));
    auto put = [&](const auto& v) { file_.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
    put(r.table); put(r.page); put(r.slot); put(r.offset); put(r.length);
    put(r.statement); put(inserted); put(bytes);
    file_.write(reinterpret_cast<const char*>(r.bytes.data()), bytes);
    put(length);
    file_.flush();
    if (!file_) return Result<void>::err(Error::writeFailed("Cannot write transaction undo spill"));
    end_ += length;
    return Result<void>::ok();
}

Result<void> UndoLog::append(UndoRecord record) {
    const auto size = sizeof(UndoRecord) + record.bytes.size();
    if (!file_.is_open() && memory_bytes_ + size > threshold_) {
        std::error_code ec;
        std::filesystem::create_directories(path_.parent_path(), ec);
        if (ec) return Result<void>::err(Error::fileOpenFailed(ec.message()));
        file_.open(path_, std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc);
        if (!file_) return Result<void>::err(Error::fileOpenFailed("Cannot open transaction undo spill"));
        for (const auto& r : memory_) {
            auto saved = write(r);
            if (saved.isErr()) {
                file_.close();
                end_ = 0;
                return saved; // memory remains authoritative
            }
        }
        memory_.clear();
        memory_.shrink_to_fit();
        memory_bytes_ = 0;
    }
    if (file_.is_open()) {
        auto saved = write(record);
        if (saved.isErr()) return saved;
    } else {
        memory_.push_back(std::move(record));
        memory_bytes_ += size;
    }
    ++count_;
    return Result<void>::ok();
}

Result<void> UndoLog::rollback(const std::function<Result<void>(const UndoRecord&)>& apply) {
    if (!file_.is_open()) {
        while (!memory_.empty()) {
            auto result = apply(memory_.back());
            if (result.isErr()) return result;
            memory_bytes_ -= sizeof(UndoRecord) + memory_.back().bytes.size();
            memory_.pop_back();
            --count_;
        }
    } else {
        while (end_ != 0) {
            file_.clear();
            file_.seekg(static_cast<std::streamoff>(end_ - 8));
            uint64_t length = 0;
            file_.read(reinterpret_cast<char*>(&length), sizeof(length));
            if (!file_ || length < 35 || length > end_ || length > 65536)
                return Result<void>::err(Error::readFailed("Invalid transaction undo spill record"));
            file_.seekg(static_cast<std::streamoff>(end_ - length));
            UndoRecord r;
            uint8_t inserted = 0;
            uint32_t bytes = 0;
            auto get = [&](auto& v) { file_.read(reinterpret_cast<char*>(&v), sizeof(v)); };
            get(r.table); get(r.page); get(r.slot); get(r.offset); get(r.length);
            get(r.statement); get(inserted); get(bytes);
            if (bytes != length - 35) return Result<void>::err(Error::readFailed("Invalid undo size"));
            r.inserted = inserted;
            r.bytes.resize(bytes);
            file_.read(reinterpret_cast<char*>(r.bytes.data()), bytes);
            if (!file_) return Result<void>::err(Error::readFailed("Cannot read transaction undo spill"));
            auto result = apply(r);
            if (result.isErr()) return result;
            end_ -= length;
            --count_;
        }
    }
    clear();
    return Result<void>::ok();
}

void UndoLog::clear() {
    if (file_.is_open()) file_.close();
    std::error_code ec;
    std::filesystem::remove(path_, ec);
    memory_.clear();
    memory_bytes_ = count_ = end_ = 0;
}
} // namespace transaction
