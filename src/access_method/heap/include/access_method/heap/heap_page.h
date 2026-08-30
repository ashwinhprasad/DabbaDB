// src/access_method/heap/include/access_method/heap/heap_page.h
#pragma once

#include "storage/common/page.h"
#include "storage/page_directory/page_directory.h" // for LogicalPageId

#include <cstddef>
#include <cstdint>
#include <optional>

namespace access_method::heap_page {

// ─── On-disk layout of one heap data page ─────────────────────────────────────
//
//   ┌───────────────┐  offset 0
//   │ Page Header    │  next_page_id (u32) | slot_count (u16) | free_space_offset (u16)
//   ├───────────────┤  offset HEADER_SIZE
//   │ Slot Directory │  grows forward: [offset(u16), length(u16)] per slot
//   ├───────────────┤
//   │  (free space)  │
//   ├───────────────┤  offset free_space_offset
//   │  Record Data   │  grows backward from the end of the page
//   └───────────────┘  offset PAGE_SIZE
//
// Every record on a given page is the same fixed size (one table = one record
// size), so a tombstoned slot's offset always points at exactly enough space
// for a future record and can be reused verbatim — no compaction is ever
// needed for the fixed-size case this module implements.

inline constexpr std::size_t HEADER_SIZE = 8;
inline constexpr std::size_t SLOT_SIZE   = 4;

inline constexpr std::size_t NEXT_PAGE_ID_OFFSET       = 0;
inline constexpr std::size_t SLOT_COUNT_OFFSET         = 4;
inline constexpr std::size_t FREE_SPACE_OFFSET_OFFSET  = 6;

struct SlotEntry {
    uint16_t offset = 0;
    uint16_t length = 0; // 0 means the slot is tombstoned (deleted)

    bool isDeleted() const { return length == 0; }
};

// Resets a freshly allocated page to an empty heap page (no records, no next
// page link, free space spanning the whole record area).
void initNewPage(storage::Page& page);

storage::LogicalPageId nextPageId(const storage::Page& page);
void                   setNextPageId(storage::Page& page, storage::LogicalPageId next_page_id);

uint16_t slotCount(const storage::Page& page);

// Bytes available for a new slot + its record, i.e. the gap between the end of
// the slot directory and the start of the record data area.
std::size_t freeSpaceBytes(const storage::Page& page);

// Precondition: slot_num < slotCount(page).
SlotEntry slotAt(const storage::Page& page, uint16_t slot_num);

// Inserts `record_size` bytes from `record`. Reuses a tombstoned slot first
// (always exactly record_size, by construction); otherwise appends a new slot
// if there is room. Returns the new slot number, or nullopt if the page has no
// space for it.
std::optional<uint16_t> insertRecord(storage::Page& page, const std::byte* record,
                                      uint16_t record_size);

// Tombstones a slot (keeps its offset, zeroes its length). Returns false if
// slot_num is out of range or already deleted.
bool deleteRecord(storage::Page& page, uint16_t slot_num);

// Copies `record_size` bytes of slot_num's record into dest. Returns false if
// slot_num is out of range or tombstoned.
bool readRecord(const storage::Page& page, uint16_t slot_num, std::byte* dest,
                 uint16_t record_size);

} // namespace access_method::heap_page
