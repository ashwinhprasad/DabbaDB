// src/access_method/heap/include/access_method/heap/heap_page.h
#pragma once

#include "storage/common/page.h"
#include "storage/page_directory/page_directory.h" // for LogicalPageId

#include <cstddef>
#include <cstdint>
#include <optional>
#include <functional>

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
// With variable-length records (VARCHAR), records on the same page can have
// different sizes. The slot directory tracks each record's actual length.
// Tombstoned slots preserve their length (indicating available space for reuse)
// and mark offset with TOMBSTONE_OFFSET_MARKER.

inline constexpr std::size_t HEADER_SIZE = 8;
inline constexpr std::size_t SLOT_SIZE   = 4;

// Tombstone marker: high bit (bit 15) of the length field.
// This allows us to preserve both offset and original length when deleting.
inline constexpr uint16_t TOMBSTONE_FLAG = 0x8000;
inline constexpr uint16_t LENGTH_MASK    = 0x7FFF;

inline constexpr std::size_t NEXT_PAGE_ID_OFFSET       = 0;
inline constexpr std::size_t SLOT_COUNT_OFFSET         = 4;
inline constexpr std::size_t FREE_SPACE_OFFSET_OFFSET  = 6;

struct SlotEntry {
    uint16_t offset = 0;
    uint16_t length = 0; // bit 15 = tombstone flag, bits 0-14 = actual length

    // A slot is tombstoned (deleted) if the high bit of length is set.
    // Both offset and the original length (bits 0-14) are preserved for reuse.
    bool isDeleted() const { return (length & TOMBSTONE_FLAG) != 0; }
    
    // Returns the actual length (without the tombstone flag).
    uint16_t actualLength() const { return length & LENGTH_MASK; }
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

// Inserts `record_size` bytes from `record`. First tries to reuse a tombstoned
// slot with sufficient space (important for variable-length records where slots
// may have different capacities). If no suitable tombstoned slot is found,
// appends a new slot if there is room. Returns the new slot number, or nullopt
// if the page has no space for it.
std::optional<uint16_t> insertRecord(storage::Page& page, const std::byte* record,
                                       uint16_t record_size,
                                       const std::function<bool(uint16_t)>& reserve = {});

// Tombstones a slot (marks offset with TOMBSTONE_OFFSET_MARKER, preserves
// length for future reuse). Returns false if slot_num is out of range or
// already deleted.
bool deleteRecord(storage::Page& page, uint16_t slot_num);

// Overwrites slot_num's record in place with `record_size` bytes from `record`.
// Returns false if slot_num is out of range, tombstoned, or record_size exceeds
// the slot's current length.
//
// IMPORTANT: a LIVE slot has no slack. Records grow backward from the end of the
// page with no per-slot capacity field, so the byte after a record belongs to its
// neighbour and the slot's capacity is exactly slotAt(page, slot_num).actualLength().
// Shrinking a record in place therefore forfeits the difference permanently,
// exactly as insertRecord's tombstone-reuse path does; reclaiming it needs page
// compaction, which this layer does not do.
bool updateRecord(storage::Page& page, uint16_t slot_num, const std::byte* record,
                   uint16_t record_size);

// Copies `record_size` bytes of slot_num's record into dest. Returns false if
// slot_num is out of range or tombstoned.
bool readRecord(const storage::Page& page, uint16_t slot_num, std::byte* dest,
                 uint16_t record_size);

} // namespace access_method::heap_page
