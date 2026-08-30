// src/storage/page_directory/include/storage/page_directory/array_page_directory.h
#pragma once

#include "storage/disk/disk_manager.h"
#include "storage/common/page.h"
#include "storage/page_directory/page_directory.h"
#include "storage/common/result.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace storage {

// ─── On-disk format ───────────────────────────────────────────────────────────

// NOTE: this format is NATIVE-ENDIAN and not portable across architectures,
// consistent with Page::read/write which memcpy the host representation.
//
// The magic doubles as an endianness guard: byte-swapped it is
// 0x4170ECD1B0ADBBDA, which is not equal to itself, so a foreign-endian file
// fails the magic check instead of being silently misread.
inline constexpr uint64_t DIRECTORY_MAGIC          = 0xDABBADB0D1EC7041ULL;
inline constexpr uint32_t DIRECTORY_FORMAT_VERSION = 1;

inline constexpr const char* DIRECTORY_FILE_NAME = "directory.dbb";
inline constexpr const char* DATA_FILE_EXTENSION = ".dbb";

// ─── Entry geometry ───────────────────────────────────────────────────────────

inline constexpr std::size_t DIRECTORY_ENTRY_SIZE       = 8;
inline constexpr std::size_t ENTRIES_PER_DIRECTORY_PAGE = PAGE_SIZE / DIRECTORY_ENTRY_SIZE;

// Physical page 0 of directory.dbb holds the header, so the entry array starts
// at physical page 1. The logical layout is otherwise exactly:
//
//     entry page 0 -> logical ids    0 ..  511
//     entry page 1 -> logical ids  512 .. 1023
//     entry page 2 -> logical ids 1024 .. 1535
//
inline constexpr PageId DIRECTORY_HEADER_PAGE_ID      = 0;
inline constexpr PageId DIRECTORY_FIRST_ENTRY_PAGE_ID = 1;

// Byte offsets of the two fields within one 8-byte entry.
inline constexpr std::size_t ENTRY_FILE_ID_OFFSET          = 0;
inline constexpr std::size_t ENTRY_PHYSICAL_PAGE_ID_OFFSET = 4;

static_assert(PAGE_SIZE % DIRECTORY_ENTRY_SIZE == 0,
              "Entries must tile a page exactly; a partial trailing entry would "
              "straddle a page boundary.");
static_assert(ENTRIES_PER_DIRECTORY_PAGE == 512,
              "The directory layout is documented as 512 entries per page.");
static_assert(ENTRY_PHYSICAL_PAGE_ID_OFFSET + sizeof(PageId) == DIRECTORY_ENTRY_SIZE,
              "The two entry fields must exactly fill the 8-byte stride.");

// ─── Header byte layout ───────────────────────────────────────────────────────

inline constexpr std::size_t HEADER_MAGIC_OFFSET                  = 0;   // uint64_t
inline constexpr std::size_t HEADER_VERSION_OFFSET                = 8;   // uint32_t
inline constexpr std::size_t HEADER_PAGE_SIZE_OFFSET              = 12;  // uint32_t
inline constexpr std::size_t HEADER_ENTRY_SIZE_OFFSET             = 16;  // uint32_t
inline constexpr std::size_t HEADER_ENTRIES_PER_PAGE_OFFSET       = 20;  // uint32_t
inline constexpr std::size_t HEADER_NEXT_LOGICAL_PAGE_OFFSET      = 24;  // LogicalPageId
inline constexpr std::size_t HEADER_CURRENT_FILE_ID_OFFSET        = 28;  // FileId
inline constexpr std::size_t HEADER_CURRENT_FILE_NEXT_PAGE_OFFSET = 32;  // PageId
inline constexpr std::size_t HEADER_MAX_PAGES_PER_FILE_OFFSET     = 36;  // uint32_t
// Offsets 40, 44, 48 are reserved and written as zero in format v1. They are
// earmarked for a free-list head, a free-list count, and a header checksum.
//
// Deliberately NOT stored: a separate next_file_id (under a monotonic allocator
// it is always current_file_id + 1, and storing both creates a field pair that
// can disagree — a corruption state with no recovery rule) and num_allocated
// (equal to next_logical_page_id while there is no free()).

// ─── Allocation geometry ──────────────────────────────────────────────────────

// 2^18 pages x 4 KiB = 1 GiB per data file. At that size a 16 TiB database is
// 16384 files in one directory, which is large but fine on ext4/xfs; 256 MiB
// files would mean 65536, which starts to hurt directory lookups.
//
// The value in force is recorded in the header, so an existing database keeps
// its original geometry if this constant is ever changed.
inline constexpr PageId MAX_PAGES_PER_FILE = 1u << 18;

// 4096 pages x 4 KiB = 16 MiB of cache, mapping ~2M logical pages (8 GiB of
// data). The directory is cold relative to the buffer pool and rebuilding the
// cache costs one read per page actually touched, so a flush-and-clear is an
// adequate substitute for an LRU at this scale.
inline constexpr std::size_t DIRECTORY_CACHE_MAX_PAGES = 4096;

// ─── Address arithmetic ───────────────────────────────────────────────────────

// Which physical page of directory.dbb holds this logical id's entry.
constexpr PageId directoryPageIdFor(LogicalPageId logical_page_id) {
    return static_cast<PageId>(logical_page_id / ENTRIES_PER_DIRECTORY_PAGE)
         + DIRECTORY_FIRST_ENTRY_PAGE_ID;
}

// Which of the 512 slots within that page.
constexpr std::size_t slotIndexFor(LogicalPageId logical_page_id) {
    return static_cast<std::size_t>(logical_page_id % ENTRIES_PER_DIRECTORY_PAGE);
}

// Byte offset of the entry within that page.
constexpr std::size_t entryOffsetFor(LogicalPageId logical_page_id) {
    return slotIndexFor(logical_page_id) * DIRECTORY_ENTRY_SIZE;
}

// ─── DirectoryEntry ───────────────────────────────────────────────────────────

// The in-memory shape of one entry. It is NEVER memcpy'd to or from a page:
// serialisation goes through explicit per-field Page::write<uint32_t> calls at
// fixed offsets. See ArrayPageDirectory::writeEntry for why that matters.
struct DirectoryEntry {
    FileId file_id          = INVALID_FILE_ID;
    PageId physical_page_id = 0;

    bool isAllocated() const { return file_id != INVALID_FILE_ID; }
};

static_assert(sizeof(DirectoryEntry) == DIRECTORY_ENTRY_SIZE,
              "DirectoryEntry has grown or gained padding. The on-disk stride is "
              "pinned at 8 bytes by explicit offsets, so this only warns that the "
              "in-memory and on-disk shapes have diverged.");

// ─── ArrayPageDirectory ───────────────────────────────────────────────────────

// A flat, disk-backed array of {file_id, physical_page_id} entries indexed
// directly by logical page id, stored in `data_dir/directory.dbb`. Data pages
// live in `data_dir/<file_id>.dbb`.
//
// DURABILITY: DiskManager::writePage flushes to the OS but never calls fsync, so
// everything here protects against process crash, not power loss. Real
// durability needs an fsync hook on DiskManager.
class ArrayPageDirectory final : public PageDirectory {
public:
    // Factory rather than a public constructor: opening reads and validates the
    // header, which can fail, and constructors cannot return a Result.
    //
    // max_pages_per_file is recorded in the header on first creation and read
    // back thereafter, so an existing database keeps its original geometry.
    // Tests pass a small value to exercise file rollover without allocating a
    // quarter of a million pages.
    static Result<std::unique_ptr<ArrayPageDirectory>> open(
        DiskManager&          disk_manager,
        std::filesystem::path data_dir,
        PageId                max_pages_per_file = MAX_PAGES_PER_FILE);

    ~ArrayPageDirectory() override;

    // Non-copyable and non-movable (inherited; restated for clarity at the
    // concrete type). Holds a DiskManager& that must outlive it.
    ArrayPageDirectory(const ArrayPageDirectory&)            = delete;
    ArrayPageDirectory& operator=(const ArrayPageDirectory&) = delete;
    ArrayPageDirectory(ArrayPageDirectory&&)                 = delete;
    ArrayPageDirectory& operator=(ArrayPageDirectory&&)      = delete;

    // ── PageDirectory ─────────────────────────────────────────────────────────
    Result<AllocatedPage>    allocate() override;
    Result<AllocatedPage>    allocateInFile(const std::string& file_name) override;
    Result<PhysicalLocation> resolve(LogicalPageId logical_page_id) override;
    Result<void>             flush() override;
    LogicalPageId            pageCount() const override;

    // Path of the data file backing a given file id. Public for tests; clients
    // should use resolve() and stay ignorant of the naming convention.
    std::filesystem::path pathForFile(FileId file_id) const;

private:
    struct CachedDirectoryPage {
        Page page;
        bool dirty = false;
    };

    ArrayPageDirectory(DiskManager&          disk_manager,
                       std::filesystem::path data_dir,
                       PageId                max_pages_per_file);

    // Every helper below assumes mutex_ is already held by the caller.
    Result<void>                 loadOrInitialiseHeader();
    Result<void>                 writeHeader(LogicalPageId next_logical_page_id,
                                             FileId        current_file_id,
                                             PageId        current_file_next_page);
    Result<CachedDirectoryPage*> loadDirectoryPage(PageId directory_page_id);
    Result<void>                 writeEntry(LogicalPageId logical_page_id,
                                            FileId        file_id,
                                            PageId        physical_page_id);
    Result<void>                 flushDirtyPages();
    Result<void>                 evictIfOversized();

    DiskManager&          disk_manager_;
    std::filesystem::path data_dir_;
    std::filesystem::path directory_path_;

    // A single coarse mutex guarding the cache and all header state. This is a
    // decision, not an oversight: the directory is tiny and cold compared to the
    // buffer pool, and a cached resolve() is a hash lookup plus two 4-byte
    // reads. The one real cost is that a cold resolve() holds this lock across a
    // disk read, serialising other resolves for its duration; if that ever
    // matters, the fix is per-page loading with a condition_variable, not finer
    // locks over the cache.
    //
    // LOCK ORDERING: this mutex is always taken before DiskManager's, and
    // DiskManager never calls back into a PageDirectory, so no cycle can form.
    mutable std::mutex mutex_;

    std::unordered_map<PageId, CachedDirectoryPage> cache_;

    // File registry: maps file names to {FileId, next_page_in_file}
    // Also maintains reverse mapping for resolve()
    std::unordered_map<std::string, std::pair<FileId, PageId>> file_registry_;
    std::unordered_map<FileId, std::string> file_id_to_name_;
    FileId next_file_id_ = FIRST_DATA_FILE_ID;

    LogicalPageId next_logical_page_id_    = 0;
    FileId        current_file_id_         = FIRST_DATA_FILE_ID;
    PageId        current_file_next_page_  = 0;
    PageId        max_pages_per_file_      = MAX_PAGES_PER_FILE;
    PageId        directory_pages_on_disk_ = 0;
};

} // namespace storage
