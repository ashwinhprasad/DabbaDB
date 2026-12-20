// src/access_method/heap/src/table_iterator.cpp
#include "access_method/heap/table_iterator.h"

#include "access_method/heap/heap_page.h"

#include <vector>

namespace access_method {

TableIterator::TableIterator(storage::BufferPoolManager* bpm, const Schema* schema,
                              storage::LogicalPageId first_page_id, storage::LogicalPageId table_id,
                              transaction::Transaction* txn)
    : bpm_(bpm), schema_(schema), current_page_id_(first_page_id), current_slot_(0),
      table_id_(table_id), txn_(txn) {
    if (txn_) {
        auto locked = txn_->lock(transaction::Resource::tableLock(table_id_), transaction::LockMode::IS);
        if (locked.isErr()) { error_ = locked.error(); return; }
    }
    advanceToNextLive();
}

void TableIterator::next() {
    if (error_) return;
    ++current_slot_;
    advanceToNextLive();
}

void TableIterator::advanceToNextLive() {
    while (bpm_ != nullptr && current_page_id_ != storage::INVALID_LOGICAL_PAGE_ID) {
        auto guard_result = bpm_->fetchRead(current_page_id_);
        if (guard_result.isErr()) {
            error_ = guard_result.error();
            return;
        }
        auto guard = guard_result.take();
        const uint16_t count = heap_page::slotCount(guard.page());

        while (current_slot_ < count) {
            if (txn_) {
                // Tombstones may be uncommitted deletes. Lock BEFORE deciding
                // visibility, release the page latch while waiting, then reread.
                guard.drop();
                auto locked = txn_->lock(transaction::Resource::row(table_id_, current_page_id_, current_slot_),
                                         transaction::LockMode::S);
                if (locked.isErr()) { error_ = locked.error(); return; }
                auto fetched = bpm_->fetchRead(current_page_id_);
                if (fetched.isErr()) { error_ = fetched.error(); return; }
                guard = fetched.take();
            }
            if (!heap_page::slotAt(guard.page(), current_slot_).isDeleted()) {
                return; // positioned on a live row
            }
            ++current_slot_;
        }

        current_page_id_ = heap_page::nextPageId(guard.page());
        current_slot_    = 0;
    }
    bpm_ = nullptr; // end of chain
}

storage::Result<Row> TableIterator::row() const {
    if (error_) return storage::Result<Row>::err(*error_);
    auto guard_result = bpm_->fetchRead(current_page_id_);
    if (guard_result.isErr()) {
        return storage::Result<Row>::err(guard_result.error());
    }
    auto guard = guard_result.take();

    // For variable-length records, use the actual stored length from the slot.
    heap_page::SlotEntry slot = heap_page::slotAt(guard.page(), current_slot_);
    if (slot.isDeleted()) {
        return storage::Result<Row>::err(
            storage::Error::recordNotFound("Iterator is not positioned on a live row"));
    }

    const uint16_t actual_length = slot.actualLength();
    std::vector<std::byte> buffer(actual_length);
    if (!heap_page::readRecord(guard.page(), current_slot_, buffer.data(), actual_length)) {
        return storage::Result<Row>::err(
            storage::Error::recordNotFound("Iterator is not positioned on a live row"));
    }
    return Row::deserialize(*schema_, buffer.data());
}

} // namespace access_method
