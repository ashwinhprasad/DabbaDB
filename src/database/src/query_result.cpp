// src/database/src/query_result.cpp
#include "database/query_result.h"

namespace db {

const char* stageName(Stage stage) {
    switch (stage) {
        case Stage::Parse:    return "parse";
        case Stage::Bind:     return "bind";
        case Stage::Plan:     return "plan";
        case Stage::Execute:  return "execute";
        case Stage::Internal: return "internal";
    }
    return "unknown";
}

const char* errorCodeName(storage::Error::Code code) {
    using Code = storage::Error::Code;
    switch (code) {
        case Code::FileOpenFailed:         return "FileOpenFailed";
        case Code::ReadFailed:             return "ReadFailed";
        case Code::WriteFailed:            return "WriteFailed";
        case Code::InvalidPageNumber:      return "InvalidPageNumber";
        case Code::InvalidPageContent:     return "InvalidPageContent";
        case Code::SeekFailed:             return "SeekFailed";
        case Code::BufferPoolFull:         return "BufferPoolFull";
        case Code::InvalidLogicalPageId:   return "InvalidLogicalPageId";
        case Code::PageNotAllocated:       return "PageNotAllocated";
        case Code::DirectoryCorrupted:     return "DirectoryCorrupted";
        case Code::OutOfSpace:             return "OutOfSpace";
        case Code::SchemaInvalid:          return "SchemaInvalid";
        case Code::RecordTooLarge:         return "RecordTooLarge";
        case Code::RecordNotFound:         return "RecordNotFound";
        case Code::TableCorrupted:         return "TableCorrupted";
        case Code::InvalidRow:             return "InvalidRow";
        case Code::TableNotFound:          return "TableNotFound";
        case Code::DuplicateTable:         return "DuplicateTable";
        case Code::CatalogCorrupted:       return "CatalogCorrupted";
        case Code::Internal:               return "Internal";
        case Code::TypeMismatch:           return "TypeMismatch";
        case Code::ColumnNotFound:         return "ColumnNotFound";
        case Code::PlanInvalid:            return "PlanInvalid";
        case Code::ExecutorNotInitialized: return "ExecutorNotInitialized";
        case Code::LockTimeout:            return "LockTimeout";
        case Code::TransactionAborted:     return "TransactionAborted";
    }
    return "Unknown";
}

} // namespace db
