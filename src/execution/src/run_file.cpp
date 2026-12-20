// src/execution/src/run_file.cpp
#include "execution/run_file.h"

#include <cstring>
#include <system_error>

namespace execution {

using access_method::Row;
using access_method::Schema;
using storage::Error;
using storage::Result;

namespace {

constexpr std::size_t HEADER_SIZE = sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint16_t);

} // namespace

void TempFile::remove() {
    if (path_.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove(path_, ec);
    path_.clear();
}

Result<RunWriter> RunWriter::create(const std::filesystem::path& path, const Schema& schema) {
    RunWriter writer;
    writer.out_.open(path, std::ios::binary | std::ios::trunc);
    if (!writer.out_) {
        return Result<RunWriter>::err(
            Error::fileOpenFailed("Cannot create sort run file " + path.string()));
    }
    writer.schema_ = &schema;
    writer.buffer_.resize(schema.rowSize());
    return Result<RunWriter>::ok(std::move(writer));
}

Result<void> RunWriter::append(const Tuple& tuple) {
    auto size_result = tuple.row.serialize(*schema_, buffer_.data());
    if (size_result.isErr()) {
        return Result<void>::err(size_result.error());
    }
    const uint32_t row_len  = size_result.value();
    const uint32_t page_id  = tuple.rid.page_id;
    const uint16_t slot_num = tuple.rid.slot_num;

    out_.write(reinterpret_cast<const char*>(&row_len), sizeof(row_len));
    out_.write(reinterpret_cast<const char*>(&page_id), sizeof(page_id));
    out_.write(reinterpret_cast<const char*>(&slot_num), sizeof(slot_num));
    out_.write(reinterpret_cast<const char*>(buffer_.data()), row_len);
    if (!out_) {
        return Result<void>::err(Error::writeFailed("Writing a sort run file failed"));
    }
    return Result<void>::ok();
}

Result<void> RunWriter::finish() {
    out_.flush();
    const bool good = static_cast<bool>(out_);
    out_.close();
    if (!good) {
        return Result<void>::err(Error::writeFailed("Flushing a sort run file failed"));
    }
    return Result<void>::ok();
}

Result<RunReader> RunReader::open(const std::filesystem::path& path, const Schema& schema) {
    RunReader reader;
    reader.in_.open(path, std::ios::binary);
    if (!reader.in_) {
        return Result<RunReader>::err(
            Error::fileOpenFailed("Cannot open sort run file " + path.string()));
    }
    reader.schema_ = &schema;
    reader.buffer_.resize(schema.rowSize());
    return Result<RunReader>::ok(std::move(reader));
}

Result<bool> RunReader::next(Tuple* out) {
    char header[HEADER_SIZE];
    in_.read(header, HEADER_SIZE);
    if (in_.gcount() == 0 && in_.eof()) {
        return Result<bool>::ok(false);
    }
    if (static_cast<std::size_t>(in_.gcount()) != HEADER_SIZE) {
        return Result<bool>::err(Error::readFailed("Truncated record header in a sort run file"));
    }

    uint32_t row_len;
    uint32_t page_id;
    uint16_t slot_num;
    std::memcpy(&row_len, header, sizeof(row_len));
    std::memcpy(&page_id, header + sizeof(row_len), sizeof(page_id));
    std::memcpy(&slot_num, header + sizeof(row_len) + sizeof(page_id), sizeof(slot_num));

    if (row_len > buffer_.size()) {
        return Result<bool>::err(Error::readFailed("Corrupt record length in a sort run file"));
    }
    in_.read(reinterpret_cast<char*>(buffer_.data()), row_len);
    if (static_cast<uint32_t>(in_.gcount()) != row_len) {
        return Result<bool>::err(Error::readFailed("Truncated record in a sort run file"));
    }

    auto row_result = Row::deserialize(*schema_, buffer_.data());
    if (row_result.isErr()) {
        return Result<bool>::err(row_result.error());
    }
    out->row          = row_result.take();
    out->rid.page_id  = page_id;
    out->rid.slot_num = slot_num;
    return Result<bool>::ok(true);
}

} // namespace execution
