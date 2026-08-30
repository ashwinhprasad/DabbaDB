// src/storage/page_directory/include/storage/page_directory/page_directory.h
#pragma once

#include "storage/common/page.h"
#include "storage/common/result.h"

#include <cstdint>
#include <filesystem>
#include <limits>

namespace storage {

// ─── Identifier types ─────────────────────────────────────────────────────────

// The database-wide, location-independent name of a page. The BufferPoolManager
// and everything above it deal only in these; only a PageDirectory knows where a
// logical page actually lives on disk.
//
// 32 bits is deliberate. 2^32 pages x 4 KiB is 16 TiB of addressable data, which
// is not the binding constraint here. What decides it is the other direction:
// logical ids are the natural thing to store *inside* pages later (B+tree child
// pointers, overflow chains, free-list links). At 4 bytes they match PageId and
// pack cleanly; at 8 bytes every index node would lose half its fanout.
using LogicalPageId = uint32_t;

// Identifies one backing data file. A concrete directory resolves it to a path;
// clients never construct one and never see one.
using FileId = uint32_t;

// File id 0 is reserved and never handed out. That is what makes an all-zero
// directory entry — which is exactly what a never-written region of the
// directory file reads back as — unambiguously mean "unallocated".
inline constexpr FileId INVALID_FILE_ID    = 0;
inline constexpr FileId FIRST_DATA_FILE_ID = 1;

// Logical id 0 IS a valid page (it is the first id allocate() returns), so this
// sentinel has to live at the top of the range rather than at zero.
inline constexpr LogicalPageId INVALID_LOGICAL_PAGE_ID =
    std::numeric_limits<LogicalPageId>::max();

inline constexpr LogicalPageId MAX_LOGICAL_PAGE_ID = INVALID_LOGICAL_PAGE_ID - 1;

// ─── PhysicalLocation ─────────────────────────────────────────────────────────

// Where a logical page actually lives: a file, and a page number within it from
// which DiskManager derives the byte offset.
//
// This carries a resolved path rather than a FileId on purpose. Handing back a
// FileId would force every client to know the file-naming convention, which is
// precisely the policy this abstraction exists to hide.
struct PhysicalLocation {
    std::filesystem::path file_path;
    PageId                page_id = 0;
};

// What allocate() hands back: the new logical id together with the location it
// was bound to, so a caller never has to immediately resolve() what it just
// allocated.
struct AllocatedPage {
    LogicalPageId    page_id = INVALID_LOGICAL_PAGE_ID;
    PhysicalLocation location;
};

// ─── PageDirectory ────────────────────────────────────────────────────────────

// Maps logical page ids onto physical (file, page) locations.
//
// Clients hold a reference to this base class so the mapping strategy can be
// replaced without touching them.
//
// THREAD SAFETY: implementations must be internally thread-safe. The
// BufferPoolManager calls in from user threads and from its background flusher
// concurrently, and deliberately does so without holding its own latch.
class PageDirectory {
public:
    virtual ~PageDirectory() = default;

    // Non-copyable and non-movable. Clients hold long-lived references to the
    // base subobject, and a moved-from directory underneath such a reference
    // would be a silent use-after-move. Implementations are handed out as
    // std::unique_ptr, so neither operation is needed.
    PageDirectory(const PageDirectory&)            = delete;
    PageDirectory& operator=(const PageDirectory&) = delete;
    PageDirectory(PageDirectory&&)                 = delete;
    PageDirectory& operator=(PageDirectory&&)      = delete;

    // ── Public API ────────────────────────────────────────────────────────────

    // Reserves the next logical page id and durably records a backing location
    // for it. The returned id is never reused.
    //
    // IMPORTANT: the location is RESERVED, NOT MATERIALISED. Nothing has been
    // written there yet, so DiskManager::readPage on it fails with
    // InvalidPageNumber until somebody writes it. BufferPoolManager::newPage()
    // must therefore hand back a zero-filled frame rather than reading it in.
    virtual Result<AllocatedPage> allocate() = 0;

    // Allocates a page in a specific file. If the file doesn't exist yet, a new
    // FileId is assigned to it. If it does exist, pages are appended to it.
    // The file_name should be a simple name like "table_42" (no directory path,
    // no extension); the directory will construct the full path internally.
    //
    // Like allocate(), the location is RESERVED, NOT MATERIALISED.
    virtual Result<AllocatedPage> allocateInFile(const std::string& file_name) = 0;

    // Translates a logical page id to the file and page it lives in.
    //
    // Not const: an implementation may perform I/O and populate a cache here.
    // The rule this codebase uses is "const means it cannot touch the disk".
    virtual Result<PhysicalLocation> resolve(LogicalPageId logical_page_id) = 0;

    // Makes all pending mapping state durable. Safe to call redundantly.
    virtual Result<void> flush() = 0;

    // Number of logical ids ever handed out; equivalently, the exclusive upper
    // bound on allocated ids. Cannot fail and performs no I/O, hence const.
    virtual LogicalPageId pageCount() const = 0;

protected:
    PageDirectory() = default;
};

} // namespace storage
