// src/storage/page_directory/src/array_page_directory.cpp
#include "storage/page_directory/array_page_directory.h"

#include <array>
#include <cstring>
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
      file_registry_path_(data_dir_ / FILE_REGISTRY_FILE_NAME),
      max_pages_per_file_(max_pages_per_file) {}

ArrayPageDirectory::~ArrayPageDirectory() {
    // Best effort, mirroring DiskManager's destructor: an error here cannot be
    // reported and throwing from a destructor is undefined behaviour. With
    // write-through allocation there is normally nothing dirty. Call flush()
    // explicitly if you need to observe the result.
    std::lock_guard<std::mutex> lock(mutex_);
    (void)flushDirtyPages();
    (void)flushRegistryDirtyPages();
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

    std::error_code registry_ec;
    const auto registry_size =
        std::filesystem::file_size(directory->file_registry_path_, registry_ec);
    directory->registry_pages_on_disk_ =
        registry_ec ? 0 : static_cast<PageId>(registry_size / PAGE_SIZE);

    // Not yet shared with any other thread, but the helpers assert the lock.
    std::lock_guard<std::mutex> lock(directory->mutex_);
    auto header_result = directory->loadOrInitialiseHeader();
    if (header_result.isErr()) {
        return Out::err(header_result.error());
    }

    // Must run after loadOrInitialiseHeader(): both start from a directory-wide
    // "brand new" assumption, but neither depends on the other's output, so
    // order here only matters for keeping construction linear and readable.
    auto registry_result = directory->loadOrInitialiseFileRegistry();
    if (registry_result.isErr()) {
        return Out::err(registry_result.error());
    }

    return Out::ok(std::move(directory));
}

// ─── Public API ───────────────────────────────────────────────────────────────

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

        // Durably bump file_registry.dbb's next-page counter BEFORE the
        // directory entry below references physical_page_id. A crash between
        // the two leaves the counter one ahead of what was ever actually
        // referenced — physical_page_id is silently skipped on the next
        // allocation into this file, which wastes a page but never aliases
        // one. The reverse order would risk the opposite: a directory entry
        // durably claims physical_page_id while the registry still believes
        // it is free, so a crash there would hand the same physical_page_id
        // to a second logical page.
        auto bump_result = writeRegistryRecord(file_id, file_name, physical_page_id + 1);
        if (bump_result.isErr()) {
            return Result<AllocatedPage>::err(bump_result.error());
        }
    } else {
        // New file - assign a FileId for it
        if (file_name.size() > FILE_REGISTRY_MAX_NAME_LENGTH) {
            return Result<AllocatedPage>::err(Error::outOfSpace(
                "File name '" + file_name + "' exceeds the file registry's "
                + std::to_string(FILE_REGISTRY_MAX_NAME_LENGTH) + "-byte limit"));
        }
        if (next_file_id_ == std::numeric_limits<FileId>::max()) {
            return Result<AllocatedPage>::err(
                Error::outOfSpace("File id space is exhausted"));
        }
        file_id          = next_file_id_;
        physical_page_id = 0;

        // Register the name before anything can reference file_id. Ordering
        // mirrors entry-before-header below: a crash between the record write
        // and the count bump leaves an orphaned, unreferenced record (the
        // count still excludes it, so replay on reopen ignores it and
        // next_file_id_ reissues this same file_id to whatever name is
        // registered next). A crash after the count bump but before the
        // directory entry is written below is likewise safe — replay repopulates
        // file_id_to_name_ for a file_id no directory entry references yet.
        auto record_result = writeRegistryRecord(file_id, file_name, /*next_page_in_file=*/1);
        if (record_result.isErr()) {
            return Result<AllocatedPage>::err(record_result.error());
        }
        auto count_result = writeRegistryHeader(file_id - FIRST_DATA_FILE_ID + 1);
        if (count_result.isErr()) {
            return Result<AllocatedPage>::err(count_result.error());
        }

        next_file_id_             = file_id + 1;
        file_id_to_name_[file_id] = file_name;
    }

    const LogicalPageId logical_page_id = next_logical_page_id_;

    // Write entry then header (same crash-safety ordering as always: the entry
    // must be durable before the header advertises that this id was handed
    // out, or a crash could leave the header claiming an id is allocated with
    // no backing location behind it).
    auto entry_result = writeEntry(logical_page_id, file_id, physical_page_id);
    if (entry_result.isErr()) {
        return Result<AllocatedPage>::err(entry_result.error());
    }

    auto header_result = writeHeader(logical_page_id + 1);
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

    // Every file id ever handed out by allocateInFile() is registered in
    // file_registry.dbb and replayed into file_id_to_name_ on open(); a miss
    // here means the entry table and the file registry have drifted apart,
    // not that this is some numerically-named file predating a registration.
    auto name_it = file_id_to_name_.find(file_id);
    if (name_it == file_id_to_name_.end()) {
        std::ostringstream msg;
        msg << "Logical page " << logical_page_id << " references file id " << file_id
            << ", which has no entry in the file registry";
        return Result<PhysicalLocation>::err(Error::directoryCorrupted(msg.str()));
    }
    const std::filesystem::path file_path = data_dir_ / (name_it->second + DATA_FILE_EXTENSION);

    return Result<PhysicalLocation>::ok(PhysicalLocation{file_path, physical_page_id});
}

Result<void> ArrayPageDirectory::flush() {
    std::lock_guard<std::mutex> lock(mutex_);

    auto pages_result = flushDirtyPages();
    if (pages_result.isErr()) {
        return pages_result;
    }

    auto registry_pages_result = flushRegistryDirtyPages();
    if (registry_pages_result.isErr()) {
        return registry_pages_result;
    }

    // Note this does not call disk_manager_.flushAll(): that would flush every
    // data file the buffer pool owns, which is overreach from this layer, and
    // writePage already flushes each stream it touches.
    return writeHeader(next_logical_page_id_);
}

LogicalPageId ArrayPageDirectory::pageCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_logical_page_id_;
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
        // crash before the first allocateInFile() still leaves a valid database.
        next_logical_page_id_ = 0;
        return writeHeader(next_logical_page_id_);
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

    next_logical_page_id_ = header.read<LogicalPageId>(HEADER_NEXT_LOGICAL_PAGE_OFFSET);

    // Adopt the database's own geometry rather than the compile-time constant,
    // so bumping MAX_PAGES_PER_FILE never strands an existing database.
    const uint32_t persisted_max = header.read<uint32_t>(HEADER_MAX_PAGES_PER_FILE_OFFSET);
    if (persisted_max != 0) {
        max_pages_per_file_ = persisted_max;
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

Result<void> ArrayPageDirectory::writeHeader(LogicalPageId next_logical_page_id) {
    // Rebuilt from scratch every time rather than cached: the default ctor
    // zero-fills, which guarantees every reserved byte stays zero for future
    // format versions. A 4 KiB memset per allocate is not worth optimising.
    Page header;
    header.write<uint64_t>     (HEADER_MAGIC_OFFSET,            DIRECTORY_MAGIC);
    header.write<uint32_t>     (HEADER_VERSION_OFFSET,          DIRECTORY_FORMAT_VERSION);
    header.write<uint32_t>     (HEADER_PAGE_SIZE_OFFSET,        static_cast<uint32_t>(PAGE_SIZE));
    header.write<uint32_t>     (HEADER_ENTRY_SIZE_OFFSET,       static_cast<uint32_t>(DIRECTORY_ENTRY_SIZE));
    header.write<uint32_t>     (HEADER_ENTRIES_PER_PAGE_OFFSET, static_cast<uint32_t>(ENTRIES_PER_DIRECTORY_PAGE));
    header.write<LogicalPageId>(HEADER_NEXT_LOGICAL_PAGE_OFFSET, next_logical_page_id);
    header.write<uint32_t>     (HEADER_MAX_PAGES_PER_FILE_OFFSET, max_pages_per_file_);
    // Offsets 28, 32, 40, 44, 48 stay zero in v2.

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

    // Write-through: the entry must be durable before allocateInFile() advances
    // the header. See the ordering note there.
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

// ─── File registry ──────────────────────────────────────────────────────────────

Result<void> ArrayPageDirectory::loadOrInitialiseFileRegistry() {
    auto read_result = disk_manager_.readPage(file_registry_path_, FILE_REGISTRY_HEADER_PAGE_ID);

    if (read_result.isErr()) {
        if (read_result.error().code != Error::Code::InvalidPageNumber) {
            return Result<void>::err(read_result.error());
        }
        // Brand new (or zero-length) registry file: no files have ever been
        // registered.
        next_file_id_ = FIRST_DATA_FILE_ID;
        return writeRegistryHeader(/*registered_file_count=*/0);
    }

    const Page& header = read_result.value();

    const uint64_t magic = header.read<uint64_t>(REGISTRY_HEADER_MAGIC_OFFSET);
    if (magic != FILE_REGISTRY_MAGIC) {
        std::ostringstream msg;
        msg << "'" << file_registry_path_.string() << "' is not a DabbaDB file registry (magic 0x"
            << std::hex << magic << ", expected 0x" << FILE_REGISTRY_MAGIC << ")";
        return Result<void>::err(Error::directoryCorrupted(msg.str()));
    }

    const uint32_t version          = header.read<uint32_t>(REGISTRY_HEADER_VERSION_OFFSET);
    const uint32_t entry_size       = header.read<uint32_t>(REGISTRY_HEADER_ENTRY_SIZE_OFFSET);
    const uint32_t entries_per_page = header.read<uint32_t>(REGISTRY_HEADER_ENTRIES_PER_PAGE_OFFSET);

    if (version          != FILE_REGISTRY_FORMAT_VERSION
     || entry_size       != static_cast<uint32_t>(FILE_REGISTRY_ENTRY_SIZE)
     || entries_per_page != static_cast<uint32_t>(ENTRIES_PER_REGISTRY_PAGE)) {
        std::ostringstream msg;
        msg << "File registry geometry mismatch in '" << file_registry_path_.string()
            << "': version " << version << ", entry_size " << entry_size
            << ", entries_per_page " << entries_per_page;
        return Result<void>::err(Error::directoryCorrupted(msg.str()));
    }

    const uint32_t count = header.read<uint32_t>(REGISTRY_HEADER_COUNT_OFFSET);

    // A registry file shorter than its own header count implies truncation.
    // Without this check, loadRegistryPage()'s "not grown this far yet"
    // synthesis (see its InvalidPageNumber branch) would treat the missing
    // tail as a run of never-registered files instead of failing loudly —
    // exactly the silent-truncation failure mode directory.dbb already guards
    // against for its own entry table.
    if (count > 0) {
        const PageId required_pages = registryPageIdFor(FIRST_DATA_FILE_ID + count - 1) + 1;
        if (registry_pages_on_disk_ < required_pages) {
            std::ostringstream msg;
            msg << "File registry '" << file_registry_path_.string()
                << "' is truncated: header claims " << count
                << " registered files (needing " << required_pages
                << " registry pages) but the file holds only "
                << registry_pages_on_disk_;
            return Result<void>::err(Error::directoryCorrupted(msg.str()));
        }
    }

    // Records occupy the contiguous range [FIRST_DATA_FILE_ID, FIRST_DATA_FILE_ID
    // + count) — see the comment above FILE_REGISTRY_NAME_CAPACITY for why that
    // range can never have gaps. Replaying it rebuilds exactly the state
    // allocateInFile() had in memory before the directory was last closed.
    for (FileId file_id = FIRST_DATA_FILE_ID; file_id < FIRST_DATA_FILE_ID + count; ++file_id) {
        auto page_result = loadRegistryPage(registryPageIdFor(file_id));
        if (page_result.isErr()) {
            return Result<void>::err(page_result.error());
        }

        const Page&       page   = page_result.value()->page;
        const std::size_t offset = registryEntryOffsetFor(file_id);

        const auto name_bytes =
            page.read<std::array<char, FILE_REGISTRY_NAME_CAPACITY>>(offset + REGISTRY_ENTRY_NAME_OFFSET);
        const std::size_t name_length =
            strnlen(name_bytes.data(), FILE_REGISTRY_NAME_CAPACITY);
        const std::string file_name(name_bytes.data(), name_length);
        const PageId next_page_in_file = page.read<PageId>(offset + REGISTRY_ENTRY_NEXT_PAGE_OFFSET);

        file_id_to_name_[file_id] = file_name;
        file_registry_[file_name] = {file_id, next_page_in_file};
    }

    next_file_id_ = FIRST_DATA_FILE_ID + count;
    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::writeRegistryHeader(FileId registered_file_count) {
    Page header;
    header.write<uint64_t>(REGISTRY_HEADER_MAGIC_OFFSET,            FILE_REGISTRY_MAGIC);
    header.write<uint32_t>(REGISTRY_HEADER_VERSION_OFFSET,          FILE_REGISTRY_FORMAT_VERSION);
    header.write<uint32_t>(REGISTRY_HEADER_ENTRY_SIZE_OFFSET,       static_cast<uint32_t>(FILE_REGISTRY_ENTRY_SIZE));
    header.write<uint32_t>(REGISTRY_HEADER_ENTRIES_PER_PAGE_OFFSET, static_cast<uint32_t>(ENTRIES_PER_REGISTRY_PAGE));
    header.write<uint32_t>(REGISTRY_HEADER_COUNT_OFFSET,            registered_file_count);

    auto result = disk_manager_.writePage(file_registry_path_, FILE_REGISTRY_HEADER_PAGE_ID, header);
    if (result.isOk() && registry_pages_on_disk_ == 0) {
        registry_pages_on_disk_ = 1;
    }
    return result;
}

Result<ArrayPageDirectory::CachedDirectoryPage*>
ArrayPageDirectory::loadRegistryPage(PageId registry_page_id) {
    using Out = Result<CachedDirectoryPage*>;

    if (auto it = registry_cache_.find(registry_page_id); it != registry_cache_.end()) {
        return Out::ok(&it->second);
    }

    auto read_result = disk_manager_.readPage(file_registry_path_, registry_page_id);

    Page page;
    if (read_result.isOk()) {
        page = read_result.take();
    } else if (read_result.error().code == Error::Code::InvalidPageNumber
               && registry_page_id >= registry_pages_on_disk_) {
        // Same "not grown this far yet" case as loadDirectoryPage(): synthesise
        // a zero page rather than treat past-EOF as an error.
        page = Page{};
    } else {
        return Out::err(read_result.error());
    }

    auto evict_result = evictRegistryIfOversized();
    if (evict_result.isErr()) {
        return Out::err(evict_result.error());
    }

    auto [it, inserted] =
        registry_cache_.emplace(registry_page_id, CachedDirectoryPage{std::move(page), false});
    (void)inserted;
    return Out::ok(&it->second);
}

Result<void> ArrayPageDirectory::writeRegistryRecord(FileId              file_id,
                                                     const std::string&  file_name,
                                                     PageId              next_page_in_file) {
    const PageId registry_page_id = registryPageIdFor(file_id);

    auto page_result = loadRegistryPage(registry_page_id);
    if (page_result.isErr()) {
        return Result<void>::err(page_result.error());
    }

    CachedDirectoryPage* cached = page_result.value();
    const std::size_t    offset = registryEntryOffsetFor(file_id);

    // file_name.size() <= FILE_REGISTRY_MAX_NAME_LENGTH is enforced by the only
    // caller before a file_id is ever minted for it, so this never truncates.
    std::array<char, FILE_REGISTRY_NAME_CAPACITY> name_bytes{};
    std::memcpy(name_bytes.data(), file_name.data(), file_name.size());

    cached->page.write<std::array<char, FILE_REGISTRY_NAME_CAPACITY>>(
        offset + REGISTRY_ENTRY_NAME_OFFSET, name_bytes);
    cached->page.write<PageId>(offset + REGISTRY_ENTRY_NEXT_PAGE_OFFSET, next_page_in_file);
    cached->dirty = true;

    // Write-through, same as writeEntry(): the caller depends on this being
    // durable before it writes the directory entry that references file_id.
    auto write_result =
        disk_manager_.writePage(file_registry_path_, registry_page_id, cached->page);
    if (write_result.isErr()) {
        return write_result;
    }
    cached->dirty = false;

    if (registry_page_id >= registry_pages_on_disk_) {
        registry_pages_on_disk_ = registry_page_id + 1;
    }
    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::flushRegistryDirtyPages() {
    for (auto& [registry_page_id, cached] : registry_cache_) {
        if (!cached.dirty) {
            continue;
        }
        auto result = disk_manager_.writePage(file_registry_path_, registry_page_id, cached.page);
        if (result.isErr()) {
            return result;
        }
        cached.dirty = false;
        if (registry_page_id >= registry_pages_on_disk_) {
            registry_pages_on_disk_ = registry_page_id + 1;
        }
    }
    return Result<void>::ok();
}

Result<void> ArrayPageDirectory::evictRegistryIfOversized() {
    if (registry_cache_.size() < DIRECTORY_CACHE_MAX_PAGES) {
        return Result<void>::ok();
    }

    auto result = flushRegistryDirtyPages();
    if (result.isErr()) {
        return result;
    }
    registry_cache_.clear();
    return Result<void>::ok();
}

} // namespace storage
