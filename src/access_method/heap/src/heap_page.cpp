// src/access_method/heap/src/heap_page.cpp
#include "access_method/heap/heap_page.h"

#include <cstring>

namespace access_method::heap_page {

using storage::LogicalPageId;
using storage::Page;
using storage::PAGE_SIZE;
using storage::INVALID_LOGICAL_PAGE_ID;

namespace {

std::size_t slotOffsetOffset(uint16_t slot_num) {
    return HEADER_SIZE + static_cast<std::size_t>(slot_num) * SLOT_SIZE;
}

std::size_t slotLengthOffset(uint16_t slot_num) {
    return slotOffsetOffset(slot_num) + sizeof(uint16_t);
}

void writeSlot(Page& page, uint16_t slot_num, uint16_t offset, uint16_t length) {
    page.write<uint16_t>(slotOffsetOffset(slot_num), offset);
    page.write<uint16_t>(slotLengthOffset(slot_num), length);
}

void setSlotCount(Page& page, uint16_t count) {
    page.write<uint16_t>(SLOT_COUNT_OFFSET, count);
}

void setFreeSpaceOffset(Page& page, uint16_t offset) {
    page.write<uint16_t>(FREE_SPACE_OFFSET_OFFSET, offset);
}

} // namespace

void initNewPage(Page& page) {
    setNextPageId(page, INVALID_LOGICAL_PAGE_ID);
    setSlotCount(page, 0);
    setFreeSpaceOffset(page, static_cast<uint16_t>(PAGE_SIZE));
}

LogicalPageId nextPageId(const Page& page) {
    return page.read<LogicalPageId>(NEXT_PAGE_ID_OFFSET);
}

void setNextPageId(Page& page, LogicalPageId next_page_id) {
    page.write<LogicalPageId>(NEXT_PAGE_ID_OFFSET, next_page_id);
}

uint16_t slotCount(const Page& page) {
    return page.read<uint16_t>(SLOT_COUNT_OFFSET);
}

std::size_t freeSpaceBytes(const Page& page) {
    const std::size_t directory_end = HEADER_SIZE
        + static_cast<std::size_t>(slotCount(page)) * SLOT_SIZE;
    const std::size_t record_area_start = page.read<uint16_t>(FREE_SPACE_OFFSET_OFFSET);
    return record_area_start > directory_end ? record_area_start - directory_end : 0;
}

SlotEntry slotAt(const Page& page, uint16_t slot_num) {
    SlotEntry entry;
    entry.offset = page.read<uint16_t>(slotOffsetOffset(slot_num));
    entry.length = page.read<uint16_t>(slotLengthOffset(slot_num));
    return entry;
}

std::optional<uint16_t> insertRecord(Page& page, const std::byte* record, uint16_t record_size,
                                     const std::function<bool(uint16_t)>& reserve) {
    const uint16_t count = slotCount(page);

    // First, try to reuse a tombstoned slot with sufficient space. For
    // variable-length records, slots may have different capacities.
    for (uint16_t slot_num = 0; slot_num < count; ++slot_num) {
        SlotEntry entry = slotAt(page, slot_num);
        if (entry.isDeleted() && entry.actualLength() >= record_size) {
            if (reserve && !reserve(slot_num)) continue;
            // Reuse this slot: write at the preserved offset, clear tombstone flag.
            std::memcpy(page.raw() + entry.offset, record, record_size);
            writeSlot(page, slot_num, entry.offset, record_size);
            return slot_num;
        }
    }

    // No suitable tombstoned slot found. Append a new slot if there's room.
    const std::size_t needed = SLOT_SIZE + record_size;
    if (needed > freeSpaceBytes(page)) {
        return std::nullopt;
    }
    if (reserve && !reserve(count)) return std::nullopt;

    const uint16_t free_space_offset = page.read<uint16_t>(FREE_SPACE_OFFSET_OFFSET);
    const uint16_t new_offset        = static_cast<uint16_t>(free_space_offset - record_size);

    std::memcpy(page.raw() + new_offset, record, record_size);
    writeSlot(page, count, new_offset, record_size);
    setSlotCount(page, count + 1);
    setFreeSpaceOffset(page, new_offset);

    return count;
}

bool updateRecord(Page& page, uint16_t slot_num, const std::byte* record,
                  uint16_t record_size) {
    if (slot_num >= slotCount(page)) {
        return false;
    }
    SlotEntry entry = slotAt(page, slot_num);
    if (entry.isDeleted() || record_size > entry.actualLength()) {
        return false;
    }
    std::memcpy(page.raw() + entry.offset, record, record_size);
    // The record keeps its original offset; only its length shrinks. The
    // forfeited tail stays inside this slot's extent, so no neighbouring record
    // is disturbed and free_space_offset does not move.
    writeSlot(page, slot_num, entry.offset, record_size);
    return true;
}

bool deleteRecord(Page& page, uint16_t slot_num) {
    if (slot_num >= slotCount(page)) {
        return false;
    }
    SlotEntry entry = slotAt(page, slot_num);
    if (entry.isDeleted()) {
        return false;
    }
    // Set the tombstone flag (bit 15) while preserving the length (bits 0-14).
    page.write<uint16_t>(slotLengthOffset(slot_num), entry.length | TOMBSTONE_FLAG);
    return true;
}

bool readRecord(const Page& page, uint16_t slot_num, std::byte* dest, uint16_t record_size) {
    if (slot_num >= slotCount(page)) {
        return false;
    }
    SlotEntry entry = slotAt(page, slot_num);
    if (entry.isDeleted()) {
        return false;
    }
    std::memcpy(dest, page.raw() + entry.offset, record_size);
    return true;
}

} // namespace access_method::heap_page
