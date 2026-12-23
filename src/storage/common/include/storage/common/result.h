// src/storage/include/storage/result.h
// src/storage/common/include/storage/common/result.h
#pragma once

#include <optional>
#include <string>
#include <variant>

namespace storage {

struct Error {
    enum class Code {
        FileOpenFailed,
        ReadFailed,
        WriteFailed,
        InvalidPageNumber,
        InvalidPageContent,
        SeekFailed,
        BufferPoolFull,       // every frame is pinned; nothing can be evicted
        InvalidLogicalPageId, // id >= high-water mark, or == INVALID_LOGICAL_PAGE_ID
        PageNotAllocated,     // id is in range but its directory entry is empty
        DirectoryCorrupted,   // bad magic/version/geometry, or a truncated file
        OutOfSpace,           // logical id space or file id space exhausted
        SchemaInvalid,        // bad column definition, or schema too large for one page
        RecordTooLarge,       // a row (or a CHAR value within it) exceeds its budget
        RecordNotFound,       // a RID's slot is out of range or tombstoned
        TableCorrupted,       // bad magic/version on a table's header page
        InvalidRow,           // a row's value count/types don't match its schema
        TableNotFound,        // no catalog entry for the requested table name
        DuplicateTable,       // a catalog entry already exists for this table name
        CatalogCorrupted,     // catalog bootstrap/open invariant violated
        Internal,             // an unexpected internal failure (e.g. a retry limit was exceeded)

        // Query execution (see pages/docs/execution-model.html).
        TypeMismatch,           // an expression compared/combined incompatible value types
        ColumnNotFound,         // no column with the requested name in this schema
        PlanInvalid,            // a malformed plan tree: null child, wrong arity, bad arg counts
        ExecutorNotInitialized, // next() called before init()
        LockTimeout,
        TransactionAborted,
    };

    Code        code;
    std::string message;

    static Error fileOpenFailed(const std::string& msg)    { return {Code::FileOpenFailed,    msg}; }
    static Error readFailed(const std::string& msg)        { return {Code::ReadFailed,         msg}; }
    static Error writeFailed(const std::string& msg)       { return {Code::WriteFailed,        msg}; }
    static Error invalidPageNumber(const std::string& msg) { return {Code::InvalidPageNumber,  msg}; }
    static Error invalidPageContent(const std::string& msg){ return {Code::InvalidPageContent, msg}; }
    static Error seekFailed(const std::string& msg)        { return {Code::SeekFailed,         msg}; }
    static Error bufferPoolFull(const std::string& msg)    { return {Code::BufferPoolFull,     msg}; }
    static Error invalidLogicalPageId(const std::string& msg){ return {Code::InvalidLogicalPageId, msg}; }
    static Error pageNotAllocated(const std::string& msg)  { return {Code::PageNotAllocated,   msg}; }
    static Error directoryCorrupted(const std::string& msg){ return {Code::DirectoryCorrupted, msg}; }
    static Error outOfSpace(const std::string& msg)        { return {Code::OutOfSpace,         msg}; }
    static Error schemaInvalid(const std::string& msg)     { return {Code::SchemaInvalid,      msg}; }
    static Error recordTooLarge(const std::string& msg)    { return {Code::RecordTooLarge,     msg}; }
    static Error recordNotFound(const std::string& msg)    { return {Code::RecordNotFound,     msg}; }
    static Error tableCorrupted(const std::string& msg)    { return {Code::TableCorrupted,     msg}; }
    static Error invalidRow(const std::string& msg)        { return {Code::InvalidRow,         msg}; }
    static Error tableNotFound(const std::string& msg)     { return {Code::TableNotFound,      msg}; }
    static Error duplicateTable(const std::string& msg)    { return {Code::DuplicateTable,     msg}; }
    static Error catalogCorrupted(const std::string& msg)  { return {Code::CatalogCorrupted,   msg}; }
    static Error internal(const std::string& msg)          { return {Code::Internal,           msg}; }
    static Error typeMismatch(const std::string& msg)      { return {Code::TypeMismatch,       msg}; }
    static Error columnNotFound(const std::string& msg)    { return {Code::ColumnNotFound,     msg}; }
    static Error planInvalid(const std::string& msg)       { return {Code::PlanInvalid,        msg}; }
    static Error executorNotInitialized(const std::string& msg){ return {Code::ExecutorNotInitialized, msg}; }
    static Error lockTimeout(const std::string& msg) { return {Code::LockTimeout, msg}; }
    static Error transactionAborted(const std::string& msg) { return {Code::TransactionAborted, msg}; }
};

template <typename T>
class Result {
public:
    // Success
    static Result ok(T value) {
        Result r;
        r.data_ = std::move(value);
        return r;
    }

    // Failure
    static Result err(Error error) {
        Result r;
        r.data_ = std::move(error);
        return r;
    }

    bool isOk()  const { return std::holds_alternative<T>(data_); }
    bool isErr() const { return std::holds_alternative<Error>(data_); }

    // Call isOk() before using these
    const T&     value() const { return std::get<T>(data_); }
    T&&          take()        { return std::move(std::get<T>(data_)); }
    const Error& error() const { return std::get<Error>(data_); }

private:
    std::variant<T, Error> data_;
};

// Specialisation for operations that succeed with no value (void equivalent)
template <>
class Result<void> {
public:
    static Result ok() {
        Result r;
        r.error_ = std::nullopt;
        return r;
    }

    static Result err(Error error) {
        Result r;
        r.error_ = std::move(error);
        return r;
    }

    bool isOk()  const { return !error_.has_value(); }
    bool isErr() const { return  error_.has_value(); }

    const Error& error() const { return *error_; }

private:
    std::optional<Error> error_;
};

} // namespace storage
