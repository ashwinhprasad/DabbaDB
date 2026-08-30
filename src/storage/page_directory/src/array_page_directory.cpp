// src/storage/page_directory/src/array_page_directory.cpp
#include "storage/page_directory/array_page_directory.h"

#include <limits>
#include <sstream>
#include <system_error>
#include <utility>

namespace storage {

// ─── Construction ─────────────────────────────────────────────────────────────

ArrayPageDirectory::ArrayPageDirectory(DiskManager&          disk_manager,
                                       std::filesystem::path data_dir,
                                       PageId                max_pages_per_file)
    : disk_manager_(disk_manager),
      data_dir_(std::move(data_dir)),
      directory_path_(data_dir_ / DIRECTORY_FILE_NAME),
      max_pages_per_file_(max_pages_per_file) {}

ArrayPageDirectory::~ArrayPageDirectory() {
    // Best effort, mirroring DiskManager's destructor: an error here cannot be
    // reported and throwing from a destructor is undefined behaviour. With
    // write-through allocation there is normally nothing dirty. Call flush()
    // explicitly if you need to observe the result.
    std::lock_guard<std::mutex> lock(mutex_);
    (void)flushDirtyPages();
}

Result<std::unique_ptr<ArrayPageDirectory>> ArrayPageDirectory::open(
    DiskManager&          disk_manager,
    std::filesystem::path data_dir,
    PageId                max_pages_per_file) {

    using Out = Result<std::unique_ptr<ArrayPageDirectory>>;

    if (max_pages_per_file == 0) {
        return Out::err(Error::outOfSpace("max_pages_per_file must be at least 1"));
    }

    // Not std::make_unique: the constructor is private, so that the only way to
    // obtain a directory is through open(), and only after header validation.
    std::unique_ptr<ArrayPageDirectory> directory(
        new ArrayPageDirectory(disk_manager, std::move(data_dir), max_pages_per_file));

    std::error_code ec;
    std::filesystem::create_directories(directory->data_dir_, ec);
    if (ec) {
        return Out::err(Error::fileOpenFailed("Failed to create data directory '"
                                              + directory->data_dir_.string()
                                              + "': " + ec.message()));
    }

    // error_code overload: the free-standing form of file_size throws.
    const auto size = std::filesystem::file_size(directory->directory_path_, ec);
    directory->directory_pages_on_disk_ =
        ec ? 0 : static_cast<PageId>(size / PAGE_SIZE);

    // Not yet shared with any other thread, but the helpers assert the lock.
    std::lock_guard<std::mutex> lock(directory->mutex_);
    auto header_result = directory->loadOrInitialiseHeader();
    if (header_result.isErr()) {
        return Out::err(header_result.error());
    }

    return Out::ok(std::move(directory));
}

// ─── Public API ───────────────────────────────────────────────────────────────

Result<AllocatedPage> ArrayPageDirectory::allocate() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (next_logical_page_id_ > MAX_LOGICAL_PAGE_ID) {
        return Result<AllocatedPage>::err(
            Error::outOfSpace("Logical page id space is exhausted"));
    }

    // Roll over to a fresh data file once the current one is full.
    FileId file_id          = current_file_id_;
    PageId physical_page_id = current_file_next_page_;
    if (physical_page_id >= max_pages_per_file_) {
        if (file_id == std::numeric_limits<FileId>::max()) {
            return Result<AllocatedPage>::err(
                Error::outOfSpace("File id space is exhausted"));
        }
        file_id          = file_id + 1;
        physical_page_id = 0;
    }

    const LogicalPageId logical_page_id = next_logical_page_id_;

    // Ordering is the whole crash story. The ENTRY must be durable BEFORE the
    // header advertises that this id has been handed out.
    //
    // Crash between the two: the entry for `id` is on disk but the header still
    // says `next == id`, so `id` is handed out again and its entry overwritten.
    // The orphaned entry is unreferenced because the caller never received the
    // id. Safe.
    //
    // The reverse order would produce the one genuinely bad state: a header
    // claiming `id` is allocated with no backing location behind it — an id a
    // caller may already be writing data into.
    auto entry_result = writeEntry(logical_page_id, file_id, physical_page_id);
    if (entry_result.isErr()) {
        return Result<AllocatedPage>::err(entry_result.error());
    }

    // The header must be durable before allocate() returns. Otherwise:
    // allocate() returns 5, the caller writes data into logical 5, we crash, and
    // on restart the header still says `next == 5` — so 5 is handed to a
    // different caller and two logical pages silently alias one location.
    //
    // FUTURE: to avoid a header write per allocation, persist
    // `next_logical_page_id_ + LEASE` (e.g. 64) instead of the exact value and
    // only rewrite when the in-memory counter catches up to the persisted lease.
    // Crashing then leaks up to LEASE-1 ids but can never reuse one, because the
    // persisted value is always >= any id ever handed out.
    auto header_result = writeHeader(logical_page_id + 1, file_id, physical_page_id + 1);
    if (header_result.isErr()) {
        return Result<AllocatedPage>::err(header_result.error());
    }

    // Members advance only after BOTH writes succeed, so a failed header write
    // leaves the directory in exactly its pre-allocate state. writeHeader takes
    // the new values as arguments rather than reading the members precisely so
    // that this rollback needs no saved copies.
    next_logical_page_id_   = logical_page_id + 1;
    current_file_id_        = file_id;
    current_file_next_page_ = physical_page_id + 1;

    AllocatedPage allocated;
    allocated.page_id  = logical_page_id;
    allocated.location = PhysicalLocation{pathForFile(file_id), physical_page_id};
    return Result<AllocatedPage>::ok(std::move(allocated));
}

Result<AllocatedPage> ArrayPageDirectory::allocateInFile(const std::string& file_name) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (next_logical_page_id_ > MAX_LOGICAL_PAGE_ID) {
        return Result<AllocatedPage>::err(
            Error::outOfSpace("Logical page id space is exhausted"));
    }

    // Look up or create a file registry entry for this file
    FileId file_id;
    PageId physical_page_id;
    
    auto it = file_registry_.find(file_name);
    if (it != file_registry_.end()) {
        // File already exists, append to it
        file_id          = it->second.first;
        physical_page_id = it->second.second;
        
        if (physical_page_id >= max_pages_per_file_) {
            return Result<AllocatedPage>::err(
                Error::outOfSpace("File '" + file_name + "' has reached max_pages_per_file"));
        }
    } else {
        // New file - assign a FileId for it
        if (next_file_id_ == std::numeric_limits<FileId>::max()) {
            return Result<AllocatedPage>::err(
                Error::outOfSpace("File id space is exhausted"));
        }
        file_id          = next_file_id_;
        physical_page_id = 0;
        next_file_id_    = file_id + 1;
        
        // Store the reverse mapping
        file_id_to_name_[file_id] = file_name;
    }

    const LogicalPageId logical_page_id = next_logical_page_id_;

    // Write entry then header (same crash-safety ordering as allocate())
    auto entry_result = writeEntry(logical_page_id, file_id, physical_page_id);
    if (entry_result.isErr()) {
        return Result<AllocatedPage>::err(entry_result.error());
    }

    auto header_result = writeHeader(logical_page_id + 1, current_file_id_, current_file_next_page_);
    if (header_result.isErr()) {
        return Result<AllocatedPage>::err(header_result.error());
    }

    // Update in-memory state
    next_logical_page_id_ = logical_page_id + 1;
    file_registry_[file_name] = {file_id, physical_page_id + 1};

    AllocatedPage allocated;
    allocated.page_id  = logical_page_id;
    allocated.location = PhysicalLocation{data_dir_ / (file_name + DATA_FILE_EXTENSION), physical_page_id};
    return Result<AllocatedPage>::ok(std::move(allocated));
}

Result<PhysicalLocation> ArrayPageDirectory::resolve(LogicalPageId logical_page_id) {
    std::lock_guard<std::mutex> lock(mutex_);

    // Cheap range check first. Under monotonic allocation every id below the
    // high-water mark has a written entry, so this both rejects garbage without
    // touching the disk and guarantees the load below never needs synthesis.
    if (logical_page_id >= next_logical_page_id_) {
        std::ostringstream msg;
        msg << "Logical page " << logical_page_id
            << " was never allocated (high-water mark is " << next_logical_page_id_ << ")";
        return Result<PhysicalLocation>::err(Error::invalidLogicalPageId(msg.str()));
    }

    auto page_result = loadDirectoryPage(directoryPageIdFor(logical_page_id));
    if (page_result.isErr()) {
        return Result<PhysicalLocation>::err(page_result.error());
    }

    const Page&       page   = page_result.value()->page;
    const std::size_t offset = entryOffsetFor(logical_page_id);

    const FileId file_id = page.read<FileId>(offset + ENTRY_FILE_ID_OFFSET);
    const PageId physical_page_id =
        page.read<PageId>(offset + ENTRY_PHYSICAL_PAGE_ID_OFFSET);

    if (file_id == INVALID_FILE_ID) {
        std::ostringstream msg;
        msg << "Logical page " << logical_page_id
            << " has no backing location (directory entry is empty)";
        return Result<PhysicalLocation>::err(Error::pageNotAllocated(msg.str()));
    }

    // Check if this file_id has a custom name, otherwise use the default numeric name
    std::filesystem::path file_path;
    auto name_it = file_id_to_name_.find(file_id);
    if (name_it != file_id_to_name_.end()) {
        file_path = data_dir_ / (name_it->second + DATA_FILE_EXTENSION);
    } else {
        file_path = pathForFile(file_id);
    }

    return Result<PhysicalLocation>::ok(PhysicalLocation{file_path, physical_page_id});
}

Result<void> ArrayPageDirectory::flush() {
    std::lock_guard<std::mutex> lock(mutex_);

    auto pages_result = flushDirtyPages();
    if (pages_result.isErr()) {
        return pages_result;
    }

    // Note this does not call disk_manager_.flushAll(): that would flush every
    // data file the buffer pool owns, which is overreach from this layer, and
    // writePage already flushes each stream it touches.
    return writeHeader(next_logical_page_id_, current_file_id_, current_file_next_page_);
}

LogicalPageId ArrayPageDirectory::pageCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_logical_page_id_;
}

std::filesystem::path ArrayPageDirectory::pathForFile(FileId file_id) const {
    // Convention, not a registry: file id N lives at data_dir/N.dbb.
    // std::to_string can never produce "directory", so a data file name can
    // never collide with DIRECTORY_FILE_NAME.
    return data_dir_ / (std::to_string(file_id) + DATA_FILE_EXTENSION);
}

// ─── Header ───────────────────────────────────────────────────────────────────

Result<void> ArrayPageDirectory::loadOrInitialiseHeader() {
    auto read_result = disk_manager_.readPage(directory_path_, DIRECTORY_HEADER_PAGE_ID);

    if (read_result.isErr()) {
        if (read_result.error().code != Error::Code::InvalidPageNumber) {
            return Result<void>::err(read_result.error());
        }
        // Brand new (or zero-length) directory file. Lay the header down
        // immediately, so the file is never left with a hole at page 0 and so a
        // crash before the first allocate() still leaves a valid database.
        next_logical_page_id_   = 0;
        current_file_id_        = FIRST_DATA_FILE_ID;
        current_file_next_page_ = 0;
        return writeHeader(next_logical_page_id_, current_file_id_, current_file_next_page_);
    }

    // Bound to a named local: Result::value() returns a reference into the
    // Result, so reading through a temporary Result would dangle.
    const Page& header = read_result.value();

    const uint64_t magic = header.read<uint64_t>(HEADER_MAGIC_OFFSET);
    if (magic != DIRECTORY_MAGIC) {
        std::ostringstream msg;
        msg << "'" << directory_path_.string() << "' is not a DabbaDB directory (magic 0x"
            << std::hex << magic << ", expected 0x" << DIRECTORY_MAGIC << ")";
        return Result<void>::err(Error::directoryCorrupted(msg.str()));
    }

    const uint32_t version          = header.read<uint32_t>(HEADER_VERSION_OFFSET);
    const uint32_t page_size        = header.read<uint32_t>(HEADER_PAGE_SIZE_OFFSET);
    const uint32_t entry_size       = header.read<uint32_t>(HEADER_ENTRY_SIZE_OFFSET);
    const uint32_t entries_per_page = header.read<uint32_t>(HEADER_ENTRIES_PER_PAGE_OFFSET);

    if (version          != DIRECTORY_FORMAT_VERSION
     || page_size        != static_cast<uint32_t>(PAGE_SIZE)
     || entry_size       != static_cast<uint32_t>(DIRECTORY_ENTRY_SIZE)
     || entries_per_page != static_cast<uint32_t>(ENTRIES_PER_DIRECTORY_PAGE)) {
        std::ostringstream msg;
        msg << "Directory geometry mismatch in '" << directory_path_.string()
            << "': version " << version << ", page_size " << page_size
            << ", entry_size " << entry_size
            << ", entries_per_page " << entries_per_page;
        return Result<void>::err(Error::directoryCorrupted(msg.str()));
    }

    next_logical_page_id_   = header.read<LogicalPageId>(HEADER_NEXT_LOGICAL_PAGE_OFFSET);
    current_file_id_        = header.read<FileId>(HEADER_CURRENT_FILE_ID_OFFSET);
    current_file_next_page_ = header.read<PageId>(HEADER_CURRENT_FILE_NEXT_PAGE_OFFSET);

    // Adopt the database's own geometry rather than the compile-time constant,
    // so bumping MAX_PAGES_PER_FILE never strands an existing database.
    const uint32_t persisted_max = header.read<uint32_t>(HEADER_MAX_PAGES_PER_FILE_OFFSET);
    if (persisted_max != 0) {
        max_pages_per_file_ = persisted_max;
    }

    if (current_file_id_ == INVALID_FILE_ID) {
        return Result<void>::err(Error::directoryCorrupted(
            "Directory header names the reserved file id 0 as the current file"));
    }

    // A directory file shorter than its own high-water mark implies truncation.
    // Without this check the missing tail reads back as zeros, i.e. as a run of
    // silently unallocated pages, and the database would quietly forget itself.
    if (next_logical_page_id_ > 0) {
        const PageId required_pages = directoryPageIdFor(next_logical_page_id_ - 1) + 1;
        if (directory_pages_on_disk_ < required_pages) {
            std::ostringstream msg;
            msg << "Directory file '" << directory_path_.string()
                << "' is truncated: header claims " << next_logical_page_id_
                << " allocated pages (needing " << required_pages
                << " directory pages) but the file holds only "
                << directory_pages_on_disk_;
            return Result<void>::err(Error::directoryCorrupted(msg.str()));
        }
    }

    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::writeHeader(LogicalPageId next_logical_page_id,
                                             FileId        current_file_id,
                                             PageId        current_file_next_page) {
    // Rebuilt from scratch every time rather than cached: the default ctor
    // zero-fills, which guarantees every reserved byte stays zero for future
    // format versions. A 4 KiB memset per allocate is not worth optimising.
    Page header;
    header.write<uint64_t>     (HEADER_MAGIC_OFFSET,            DIRECTORY_MAGIC);
    header.write<uint32_t>     (HEADER_VERSION_OFFSET,          DIRECTORY_FORMAT_VERSION);
    header.write<uint32_t>     (HEADER_PAGE_SIZE_OFFSET,        static_cast<uint32_t>(PAGE_SIZE));
    header.write<uint32_t>     (HEADER_ENTRY_SIZE_OFFSET,       static_cast<uint32_t>(DIRECTORY_ENTRY_SIZE));
    header.write<uint32_t>     (HEADER_ENTRIES_PER_PAGE_OFFSET, static_cast<uint32_t>(ENTRIES_PER_DIRECTORY_PAGE));
    header.write<LogicalPageId>(HEADER_NEXT_LOGICAL_PAGE_OFFSET,      next_logical_page_id);
    header.write<FileId>       (HEADER_CURRENT_FILE_ID_OFFSET,        current_file_id);
    header.write<PageId>       (HEADER_CURRENT_FILE_NEXT_PAGE_OFFSET, current_file_next_page);
    header.write<uint32_t>     (HEADER_MAX_PAGES_PER_FILE_OFFSET,     max_pages_per_file_);
    // Offsets 40, 44, 48 stay zero in v1.

    auto result = disk_manager_.writePage(directory_path_, DIRECTORY_HEADER_PAGE_ID, header);
    if (result.isOk() && directory_pages_on_disk_ == 0) {
        directory_pages_on_disk_ = 1;
    }
    return result;
}

// ─── Directory pages ──────────────────────────────────────────────────────────

Result<ArrayPageDirectory::CachedDirectoryPage*>
ArrayPageDirectory::loadDirectoryPage(PageId directory_page_id) {
    using Out = Result<CachedDirectoryPage*>;

    if (auto it = cache_.find(directory_page_id); it != cache_.end()) {
        return Out::ok(&it->second);
    }

    auto read_result = disk_manager_.readPage(directory_path_, directory_page_id);

    Page page;
    if (read_result.isOk()) {
        page = read_result.take();
    } else if (read_result.error().code == Error::Code::InvalidPageNumber
               && directory_page_id >= directory_pages_on_disk_) {
        // The directory file simply has not grown this far yet. A page that was
        // never written holds no entries, and Page's default constructor
        // zero-fills — which is exactly our "file_id == INVALID_FILE_ID"
        // encoding for an unallocated entry. Synthesise it.
        //
        // The `>= directory_pages_on_disk_` half of the guard is the important
        // one. Without it we would swallow EVERY InvalidPageNumber, and an
        // arithmetic bug producing a wild page id would come back looking like a
        // page full of unallocated entries instead of failing loudly. With it,
        // an InvalidPageNumber for a page we believe IS on disk propagates as
        // the genuine error it is.
        //
        // InvalidPageNumber is DiskManager's only "past EOF" signal and is
        // overloaded with "you passed a nonsense page id". The proper fix is
        // either a distinct error code or a DiskManager::pageCount(path)
        // accessor; not worth changing DiskManager for right now.
        page = Page{};
    } else {
        return Out::err(read_result.error());
    }

    // Must precede the insert: this can clear() the cache, which invalidates
    // pointers into it. Running it here means it can never fire between a
    // loadDirectoryPage() and the last use of the pointer it returned.
    auto evict_result = evictIfOversized();
    if (evict_result.isErr()) {
        return Out::err(evict_result.error());
    }

    auto [it, inserted] =
        cache_.emplace(directory_page_id, CachedDirectoryPage{std::move(page), false});
    (void)inserted;
    return Out::ok(&it->second);
}

Result<void> ArrayPageDirectory::writeEntry(LogicalPageId logical_page_id,
                                            FileId        file_id,
                                            PageId        physical_page_id) {
    const PageId directory_page_id = directoryPageIdFor(logical_page_id);

    auto page_result = loadDirectoryPage(directory_page_id);
    if (page_result.isErr()) {
        return Result<void>::err(page_result.error());
    }

    CachedDirectoryPage* cached = page_result.value();
    const std::size_t    offset = entryOffsetFor(logical_page_id);

    // Two explicit 4-byte writes at fixed offsets, never
    // page.write<DirectoryEntry>(offset, entry). Three reasons:
    //
    //  1. Page::write<T> memcpys sizeof(T), which includes any trailing padding
    //     the ABI inserts. {uint32, uint32} happens to be exactly 8 everywhere
    //     today, but the moment somebody adds a `uint8_t flags` field, sizeof
    //     jumps to 12, the on-disk stride silently stops being 8, and the
    //     512-entries-per-page invariant breaks with no compile error.
    //  2. Padding bytes are indeterminate. Copying them onto a page writes
    //     uninitialised memory to disk — a genuine sanitiser finding, and files
    //     whose bytes differ run to run.
    //  3. Explicit offsets make the on-disk layout the single source of truth,
    //     greppable, and trivial to keep readable from a future format v2.
    cached->page.write<FileId>(offset + ENTRY_FILE_ID_OFFSET,          file_id);
    cached->page.write<PageId>(offset + ENTRY_PHYSICAL_PAGE_ID_OFFSET, physical_page_id);
    cached->dirty = true;

    // Write-through: the entry must be durable before allocate() advances the
    // header. See the ordering note in allocate().
    auto write_result =
        disk_manager_.writePage(directory_path_, directory_page_id, cached->page);
    if (write_result.isErr()) {
        return write_result;
    }
    cached->dirty = false;

    if (directory_page_id >= directory_pages_on_disk_) {
        directory_pages_on_disk_ = directory_page_id + 1;
    }
    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::flushDirtyPages() {
    for (auto& [directory_page_id, cached] : cache_) {
        if (!cached.dirty) {
            continue;
        }
        auto result = disk_manager_.writePage(directory_path_, directory_page_id, cached.page);
        if (result.isErr()) {
            return result;
        }
        cached.dirty = false;
        if (directory_page_id >= directory_pages_on_disk_) {
            directory_pages_on_disk_ = directory_page_id + 1;
        }
    }
    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::evictIfOversized() {
    if (cache_.size() < DIRECTORY_CACHE_MAX_PAGES) {
        return Result<void>::ok();
    }

    auto result = flushDirtyPages();
    if (result.isErr()) {
        return result;
    }
    cache_.clear();
    return Result<void>::ok();
}

} // namespace storage
