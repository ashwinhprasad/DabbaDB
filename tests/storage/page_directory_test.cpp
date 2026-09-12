// tests/storage/page_directory_test.cpp
#include <gtest/gtest.h>
#include "storage/page_directory/array_page_directory.h"
#include "storage/disk/disk_manager.h"

#include <filesystem>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace storage;
namespace fs = std::filesystem;

// ─── Fixture ─────────────────────────────────────────────────────────────────

class PageDirectoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_tests";
        fs::remove_all(test_dir_); // a previously crashed run may have left state
        fs::create_directories(test_dir_);
        data_dir_           = test_dir_ / "data";
        directory_path_     = data_dir_ / DIRECTORY_FILE_NAME;
        file_registry_path_ = data_dir_ / FILE_REGISTRY_FILE_NAME;
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    fs::path test_dir_;
    fs::path data_dir_;
    fs::path directory_path_;
    fs::path file_registry_path_;
};

// ─── Allocation ───────────────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, AllocateStartsAtZeroAndIncrements) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    EXPECT_EQ(directory->pageCount(), 0u);

    for (LogicalPageId expected = 0; expected < 3; ++expected) {
        auto allocated = directory->allocateInFile("t");
        ASSERT_TRUE(allocated.isOk()) << allocated.error().message;
        EXPECT_EQ(allocated.value().page_id, expected);
        EXPECT_EQ(directory->pageCount(), expected + 1);
    }
}

TEST_F(PageDirectoryTest, AllocateResolveRoundtrip) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    ASSERT_TRUE(directory->allocateInFile("t").isOk());
    ASSERT_TRUE(directory->allocateInFile("t").isOk());

    auto first = directory->resolve(0);
    ASSERT_TRUE(first.isOk()) << first.error().message;
    EXPECT_EQ(first.value().file_path, data_dir_ / "t.dbb");
    EXPECT_EQ(first.value().page_id, 0u);

    auto second = directory->resolve(1);
    ASSERT_TRUE(second.isOk()) << second.error().message;
    EXPECT_EQ(second.value().file_path, data_dir_ / "t.dbb");
    EXPECT_EQ(second.value().page_id, 1u);
}

TEST_F(PageDirectoryTest, AllocateReturnsTheSameLocationResolveWould) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto allocated = directory->allocateInFile("t");
    ASSERT_TRUE(allocated.isOk()) << allocated.error().message;

    auto resolved = directory->resolve(allocated.value().page_id);
    ASSERT_TRUE(resolved.isOk()) << resolved.error().message;
    EXPECT_EQ(resolved.value().file_path, allocated.value().location.file_path);
    EXPECT_EQ(resolved.value().page_id,   allocated.value().location.page_id);
}

TEST_F(PageDirectoryTest, ResolveUnallocatedIdFails) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto fresh = directory->resolve(0);
    ASSERT_TRUE(fresh.isErr());
    EXPECT_EQ(fresh.error().code, Error::Code::InvalidLogicalPageId);

    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(directory->allocateInFile("t").isOk());
    }

    auto past_end = directory->resolve(3);
    ASSERT_TRUE(past_end.isErr());
    EXPECT_EQ(past_end.error().code, Error::Code::InvalidLogicalPageId);

    auto sentinel = directory->resolve(INVALID_LOGICAL_PAGE_ID);
    ASSERT_TRUE(sentinel.isErr());
    EXPECT_EQ(sentinel.error().code, Error::Code::InvalidLogicalPageId);
}

TEST_F(PageDirectoryTest, DifferentNamesGetDifferentFiles) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto alpha = directory->allocateInFile("alpha");
    auto beta  = directory->allocateInFile("beta");
    ASSERT_TRUE(alpha.isOk()) << alpha.error().message;
    ASSERT_TRUE(beta.isOk())  << beta.error().message;

    EXPECT_EQ(alpha.value().location.file_path, data_dir_ / "alpha.dbb");
    EXPECT_EQ(beta.value().location.file_path,  data_dir_ / "beta.dbb");
    EXPECT_EQ(alpha.value().location.page_id, 0u);
    EXPECT_EQ(beta.value().location.page_id,  0u);

    // Appending more to "alpha" must not disturb "beta"'s next page, and vice
    // versa -- each named file has its own independent page counter.
    auto alpha2 = directory->allocateInFile("alpha");
    ASSERT_TRUE(alpha2.isOk()) << alpha2.error().message;
    EXPECT_EQ(alpha2.value().location.file_path, data_dir_ / "alpha.dbb");
    EXPECT_EQ(alpha2.value().location.page_id, 1u);
}

// ─── Persistence (BUG-001) ────────────────────────────────────────────────────
//
// These tests reopen a directory that has NAMED files in it -- exactly the gap
// docs/bugs/001-page-directory-file-registry-not-persisted.md identified: every
// other reopen test in this file used allocateInFile() with a single name, but
// none of them previously survived a genuine process restart because the name
// registry lived only in memory.

TEST_F(PageDirectoryTest, PersistsAcrossReopen) {
    std::vector<PhysicalLocation> before;

    {
        // The DiskManager must be destroyed too, not just the directory:
        // reusing it would keep its cached fstream handles alive, so the reopen
        // path would never actually re-read the file.
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();

        for (int i = 0; i < 3; ++i) {
            auto allocated = directory->allocateInFile("t");
            ASSERT_TRUE(allocated.isOk()) << allocated.error().message;
            before.push_back(allocated.value().location);
        }
    }

    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    EXPECT_EQ(directory->pageCount(), 3u);

    for (LogicalPageId id = 0; id < 3; ++id) {
        auto resolved = directory->resolve(id);
        ASSERT_TRUE(resolved.isOk()) << resolved.error().message;
        EXPECT_EQ(resolved.value().file_path, before[id].file_path);
        EXPECT_EQ(resolved.value().page_id,   before[id].page_id);
    }

    // The high-water mark survived, so the next id continues rather than
    // restarting at 0 and aliasing an existing page.
    auto next = directory->allocateInFile("t");
    ASSERT_TRUE(next.isOk()) << next.error().message;
    EXPECT_EQ(next.value().page_id, 3u);
    // And it must continue APPENDING to the same physical file at the next
    // physical page, not restart "t" at physical page 0 -- that would alias
    // the very first page written before the reopen.
    EXPECT_EQ(next.value().location.file_path, data_dir_ / "t.dbb");
    EXPECT_EQ(next.value().location.page_id, 3u);
}

TEST_F(PageDirectoryTest, NamedFileRegistrySurvivesReopen) {
    std::vector<PhysicalLocation> alpha_before;
    std::vector<PhysicalLocation> beta_before;

    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();

        // Interleave two named files, the way two tables would.
        for (int i = 0; i < 3; ++i) {
            auto a = directory->allocateInFile("alpha");
            auto b = directory->allocateInFile("beta");
            ASSERT_TRUE(a.isOk()) << a.error().message;
            ASSERT_TRUE(b.isOk()) << b.error().message;
            alpha_before.push_back(a.value().location);
            beta_before.push_back(b.value().location);
        }
    }

    ASSERT_TRUE(fs::exists(file_registry_path_))
        << "file_registry.dbb must exist once a named file has been created";

    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    // Every logical id allocated before the reopen must still resolve to its
    // ORIGINAL named file, not the numeric "<file_id>.dbb" fallback the old,
    // in-memory-only registry produced once emptied by a restart.
    for (LogicalPageId id = 0; id < 3; ++id) {
        auto alpha_resolved = directory->resolve(2 * id);
        ASSERT_TRUE(alpha_resolved.isOk()) << alpha_resolved.error().message;
        EXPECT_EQ(alpha_resolved.value().file_path, alpha_before[id].file_path);
        EXPECT_EQ(alpha_resolved.value().page_id,   alpha_before[id].page_id);

        auto beta_resolved = directory->resolve(2 * id + 1);
        ASSERT_TRUE(beta_resolved.isOk()) << beta_resolved.error().message;
        EXPECT_EQ(beta_resolved.value().file_path, beta_before[id].file_path);
        EXPECT_EQ(beta_resolved.value().page_id,   beta_before[id].page_id);
    }

    // Continuing to append to "alpha" after the reopen must resume at physical
    // page 3, not alias page 0 by restarting the per-file counter.
    auto alpha_next = directory->allocateInFile("alpha");
    ASSERT_TRUE(alpha_next.isOk()) << alpha_next.error().message;
    EXPECT_EQ(alpha_next.value().location.file_path, data_dir_ / "alpha.dbb");
    EXPECT_EQ(alpha_next.value().location.page_id, 3u);
}

TEST_F(PageDirectoryTest, FileIdsAreNotReusedAfterReopen) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        ASSERT_TRUE(directory->allocateInFile("alpha").isOk());
    }

    // A brand new named file registered AFTER a reopen must not collide with a
    // file id that was already handed out to "alpha" in the previous session
    // (BUG-001 Defect 2: next_file_id_ used to reset to FIRST_DATA_FILE_ID on
    // every open).
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto beta = directory->allocateInFile("beta");
    ASSERT_TRUE(beta.isOk()) << beta.error().message;
    EXPECT_EQ(beta.value().location.file_path, data_dir_ / "beta.dbb");

    // "alpha" must still resolve to its own file, not to whatever "beta" would
    // have collided onto had the file id been reused.
    auto alpha_resolved = directory->resolve(0);
    ASSERT_TRUE(alpha_resolved.isOk()) << alpha_resolved.error().message;
    EXPECT_EQ(alpha_resolved.value().file_path, data_dir_ / "alpha.dbb");

    // Appending further to "alpha" must also land in alpha.dbb, not beta.dbb.
    auto alpha_next = directory->allocateInFile("alpha");
    ASSERT_TRUE(alpha_next.isOk()) << alpha_next.error().message;
    EXPECT_EQ(alpha_next.value().location.file_path, data_dir_ / "alpha.dbb");
    EXPECT_EQ(alpha_next.value().location.page_id, 1u);
}

TEST_F(PageDirectoryTest, HeaderWrittenOnCreate) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;

    ASSERT_TRUE(fs::exists(directory_path_));
    EXPECT_EQ(fs::file_size(directory_path_), PAGE_SIZE);

    auto header = dm.readPage(directory_path_, DIRECTORY_HEADER_PAGE_ID);
    ASSERT_TRUE(header.isOk()) << header.error().message;
    EXPECT_EQ(header.value().read<uint64_t>(HEADER_MAGIC_OFFSET), DIRECTORY_MAGIC);
    EXPECT_EQ(header.value().read<uint32_t>(HEADER_VERSION_OFFSET),
              DIRECTORY_FORMAT_VERSION);
}

// ─── Directory page boundary ──────────────────────────────────────────────────

TEST_F(PageDirectoryTest, CrossesDirectoryPageBoundary) {
    constexpr LogicalPageId COUNT = ENTRIES_PER_DIRECTORY_PAGE + 1; // 513

    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();

        for (LogicalPageId i = 0; i < COUNT; ++i) {
            ASSERT_TRUE(directory->allocateInFile("t").isOk());
        }

        auto last_of_first_page  = directory->resolve(511);
        auto first_of_second_page = directory->resolve(512);
        ASSERT_TRUE(last_of_first_page.isOk())   << last_of_first_page.error().message;
        ASSERT_TRUE(first_of_second_page.isOk()) << first_of_second_page.error().message;
        EXPECT_NE(last_of_first_page.value().page_id, first_of_second_page.value().page_id);
    }

    // White-box: entry 512 must live at offset 0 of directory page 2 — page 0 is
    // the header, so entry page 1 holds ids 0..511 and entry page 2 starts at
    // 512. This pins both the +1 header offset and the 8-byte stride.
    DiskManager dm;
    auto raw = dm.readPage(directory_path_, 2);
    ASSERT_TRUE(raw.isOk()) << raw.error().message;
    EXPECT_EQ(raw.value().read<FileId>(ENTRY_FILE_ID_OFFSET), FIRST_DATA_FILE_ID);
    EXPECT_EQ(raw.value().read<PageId>(ENTRY_PHYSICAL_PAGE_ID_OFFSET), 512u);

    // And everything still resolves after a genuine reopen.
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();
    for (LogicalPageId i = 0; i < COUNT; ++i) {
        ASSERT_TRUE(directory->resolve(i).isOk()) << "failed at id " << i;
    }
}

TEST_F(PageDirectoryTest, EntryStrideIsEightBytes) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    ASSERT_TRUE(directory->allocateInFile("t").isOk());
    ASSERT_TRUE(directory->allocateInFile("t").isOk());

    auto raw = dm.readPage(directory_path_, DIRECTORY_FIRST_ENTRY_PAGE_ID);
    ASSERT_TRUE(raw.isOk()) << raw.error().message;

    // Entry 1 sits at bytes 8..15: file id at 8, physical page id at 12.
    EXPECT_EQ(raw.value().read<FileId>(8),  FIRST_DATA_FILE_ID);
    EXPECT_EQ(raw.value().read<PageId>(12), 1u);
}

// ─── max_pages_per_file ───────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, AllocateInFileFailsOnceMaxPagesPerFileReached) {
    DiskManager dm;
    // Only testable because max_pages_per_file is a parameter; the real
    // 2^18 would need a quarter of a million allocations.
    auto open_result = ArrayPageDirectory::open(dm, data_dir_, /*max_pages_per_file=*/4);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    for (PageId expected = 0; expected < 4; ++expected) {
        auto allocated = directory->allocateInFile("t");
        ASSERT_TRUE(allocated.isOk()) << allocated.error().message;
        EXPECT_EQ(allocated.value().location.file_path, data_dir_ / "t.dbb");
        EXPECT_EQ(allocated.value().location.page_id, expected);
    }

    auto full = directory->allocateInFile("t");
    ASSERT_TRUE(full.isErr());
    EXPECT_EQ(full.error().code, Error::Code::OutOfSpace);

    // A DIFFERENT named file is unaffected by "t" being full.
    auto other = directory->allocateInFile("u");
    ASSERT_TRUE(other.isOk()) << other.error().message;
    EXPECT_EQ(other.value().location.file_path, data_dir_ / "u.dbb");
    EXPECT_EQ(other.value().location.page_id, 0u);
}

TEST_F(PageDirectoryTest, MaxPagesPerFileGeometrySurvivesReopen) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_, /*max_pages_per_file=*/4);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        for (int i = 0; i < 4; ++i) {
            ASSERT_TRUE(directory->allocateInFile("t").isOk());
        }
    }

    // Reopen with the DEFAULT max. The persisted geometry must win, otherwise
    // "t" would appear to have room again and a 5th page would silently alias
    // physical page 0.
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto full = directory->allocateInFile("t");
    ASSERT_TRUE(full.isErr());
    EXPECT_EQ(full.error().code, Error::Code::OutOfSpace);
}

// ─── Corruption detection ─────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, RejectsCorruptMagic) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    }

    {
        DiskManager dm;
        auto header = dm.readPage(directory_path_, DIRECTORY_HEADER_PAGE_ID);
        ASSERT_TRUE(header.isOk()) << header.error().message;
        Page corrupted = header.take();
        corrupted.write<uint64_t>(HEADER_MAGIC_OFFSET, 0xBADBADBADBADBADULL);
        ASSERT_TRUE(dm.writePage(directory_path_, DIRECTORY_HEADER_PAGE_ID, corrupted).isOk());
    }

    DiskManager dm;
    auto reopened = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(reopened.isErr());
    EXPECT_EQ(reopened.error().code, Error::Code::DirectoryCorrupted);
}

TEST_F(PageDirectoryTest, RejectsTruncatedDirectory) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        // 513 ids spread over entry pages 1 and 2, so the file is 3 pages.
        for (LogicalPageId i = 0; i < ENTRIES_PER_DIRECTORY_PAGE + 1; ++i) {
            ASSERT_TRUE(directory->allocateInFile("t").isOk());
        }
    }

    ASSERT_EQ(fs::file_size(directory_path_), PAGE_SIZE * 3);

    // Lop off the last entry page. Without the open()-time length check this
    // would read back as a run of silently unallocated pages — the database
    // quietly forgetting half of itself.
    std::error_code ec;
    fs::resize_file(directory_path_, PAGE_SIZE * 2, ec);
    ASSERT_FALSE(ec) << ec.message();

    DiskManager dm;
    auto reopened = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(reopened.isErr());
    EXPECT_EQ(reopened.error().code, Error::Code::DirectoryCorrupted);
}

TEST_F(PageDirectoryTest, RejectsCorruptFileRegistryMagic) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        ASSERT_TRUE(directory->allocateInFile("t").isOk());
    }

    {
        DiskManager dm;
        auto header = dm.readPage(file_registry_path_, FILE_REGISTRY_HEADER_PAGE_ID);
        ASSERT_TRUE(header.isOk()) << header.error().message;
        Page corrupted = header.take();
        corrupted.write<uint64_t>(REGISTRY_HEADER_MAGIC_OFFSET, 0xBADBADBADBADBADULL);
        ASSERT_TRUE(
            dm.writePage(file_registry_path_, FILE_REGISTRY_HEADER_PAGE_ID, corrupted).isOk());
    }

    DiskManager dm;
    auto reopened = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(reopened.isErr());
    EXPECT_EQ(reopened.error().code, Error::Code::DirectoryCorrupted);
}

TEST_F(PageDirectoryTest, RejectsTruncatedFileRegistry) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        // Enough distinct names to span two registry pages (64 records/page).
        for (int i = 0; i < ENTRIES_PER_REGISTRY_PAGE + 1; ++i) {
            ASSERT_TRUE(directory->allocateInFile("t" + std::to_string(i)).isOk());
        }
    }

    ASSERT_EQ(fs::file_size(file_registry_path_), PAGE_SIZE * 3);

    // Lop off the last registry page. Without the open()-time length check
    // this would read back as a run of never-registered files, silently
    // forgetting the names in the truncated tail.
    std::error_code ec;
    fs::resize_file(file_registry_path_, PAGE_SIZE * 2, ec);
    ASSERT_FALSE(ec) << ec.message();

    DiskManager dm;
    auto reopened = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(reopened.isErr());
    EXPECT_EQ(reopened.error().code, Error::Code::DirectoryCorrupted);
}

// ─── Concurrency ──────────────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, ConcurrentAllocateProducesUniqueIds) {
    constexpr int THREADS             = 8;
    constexpr int ALLOCS_PER_THREAD   = 100;

    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    std::vector<std::vector<AllocatedPage>> per_thread(THREADS);
    std::vector<std::thread>                threads;

    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < ALLOCS_PER_THREAD; ++i) {
                auto allocated = directory->allocateInFile("t");
                // ASSERT_* does not unwind correctly from a spawned thread, so
                // collect and check on the main thread after join().
                if (allocated.isOk()) {
                    per_thread[t].push_back(allocated.value());
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    std::set<LogicalPageId>                ids;
    std::set<std::pair<std::string, PageId>> locations;
    for (const auto& bucket : per_thread) {
        for (const auto& allocated : bucket) {
            ids.insert(allocated.page_id);
            locations.emplace(allocated.location.file_path.string(),
                              allocated.location.page_id);
        }
    }

    const std::size_t total = THREADS * ALLOCS_PER_THREAD;
    EXPECT_EQ(ids.size(), total)       << "logical ids were handed out twice";
    EXPECT_EQ(locations.size(), total) << "two logical pages alias one location";
    EXPECT_EQ(*ids.begin(), 0u);
    EXPECT_EQ(*ids.rbegin(), total - 1);
    EXPECT_EQ(directory->pageCount(), total);
}
