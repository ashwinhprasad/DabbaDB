// src/access_method/heap/include/access_method/heap/table_iterator.h
#pragma once

#include "access_method/heap/rid.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "transaction/transaction.h"

#include <cstdint>

namespace access_method {

// A forward-only cursor over every live row in a TableHeap, in page-chain
// order. Tombstoned slots are skipped transparently. Filtering is the
// caller's job: loop while isValid(), inspect row(), call next().
//
// Default-constructible into an "end" sentinel so Result<TableIterator> could
// be used if ever needed, mirroring ReadPageGuard/WritePageGuard.
class TableIterator {
public:
    TableIterator() = default;

    bool isValid() const { return bpm_ != nullptr || error_.has_value(); }

    // Advances to the next live row, or becomes invalid if there is none.
    // Precondition: isValid().
    void next();

    // The current row's identity. Precondition: isValid().
    RID rid() const { return RID{current_page_id_, current_slot_}; }

    // Reads and deserializes the row currently pointed at. Precondition: isValid().
    storage::Result<Row> row() const;

private:
    friend class TableHeap;

    TableIterator(storage::BufferPoolManager* bpm, const Schema* schema,
                  storage::LogicalPageId first_page_id, storage::LogicalPageId table_id,
                  transaction::Transaction* txn);

    // Walks forward from the current (page, slot) position until a live slot
    // is found, crossing page boundaries via heap_page's next-page link, or
    // exhausts the chain and marks the iterator invalid.
    void advanceToNextLive();

    storage::BufferPoolManager* bpm_             = nullptr;
    const Schema*                schema_          = nullptr;
    storage::LogicalPageId       current_page_id_ = storage::INVALID_LOGICAL_PAGE_ID;
    uint16_t                     current_slot_    = 0;
    storage::LogicalPageId table_id_ = storage::INVALID_LOGICAL_PAGE_ID;
    transaction::Transaction* txn_ = nullptr;
    std::optional<storage::Error> error_;
};

} // namespace access_method
