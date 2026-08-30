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
        data_dir_       = test_dir_ / "data";
        directory_path_ = data_dir_ / DIRECTORY_FILE_NAME;
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    fs::path test_dir_;
    fs::path data_dir_;
    fs::path directory_path_;
};

// ─── Allocation ───────────────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, AllocateStartsAtZeroAndIncrements) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    EXPECT_EQ(directory->pageCount(), 0u);

    for (LogicalPageId expected = 0; expected < 3; ++expected) {
        auto allocated = directory->allocate();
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

    ASSERT_TRUE(directory->allocate().isOk());
    ASSERT_TRUE(directory->allocate().isOk());

    auto first = directory->resolve(0);
    ASSERT_TRUE(first.isOk()) << first.error().message;
    // File ids start at 1, not 0 — id 0 is the reserved "unallocated" marker.
    EXPECT_EQ(first.value().file_path, data_dir_ / "1.dbb");
    EXPECT_EQ(first.value().page_id, 0u);

    auto second = directory->resolve(1);
    ASSERT_TRUE(second.isOk()) << second.error().message;
    EXPECT_EQ(second.value().file_path, data_dir_ / "1.dbb");
    EXPECT_EQ(second.value().page_id, 1u);
}

TEST_F(PageDirectoryTest, AllocateReturnsTheSameLocationResolveWould) {
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto allocated = directory->allocate();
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
        ASSERT_TRUE(directory->allocate().isOk());
    }

    auto past_end = directory->resolve(3);
    ASSERT_TRUE(past_end.isErr());
    EXPECT_EQ(past_end.error().code, Error::Code::InvalidLogicalPageId);

    auto sentinel = directory->resolve(INVALID_LOGICAL_PAGE_ID);
    ASSERT_TRUE(sentinel.isErr());
    EXPECT_EQ(sentinel.error().code, Error::Code::InvalidLogicalPageId);
}

// ─── Persistence ──────────────────────────────────────────────────────────────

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
            auto allocated = directory->allocate();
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
    auto next = directory->allocate();
    ASSERT_TRUE(next.isOk()) << next.error().message;
    EXPECT_EQ(next.value().page_id, 3u);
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
            ASSERT_TRUE(directory->allocate().isOk());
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

    ASSERT_TRUE(directory->allocate().isOk());
    ASSERT_TRUE(directory->allocate().isOk());

    auto raw = dm.readPage(directory_path_, DIRECTORY_FIRST_ENTRY_PAGE_ID);
    ASSERT_TRUE(raw.isOk()) << raw.error().message;

    // Entry 1 sits at bytes 8..15: file id at 8, physical page id at 12.
    EXPECT_EQ(raw.value().read<FileId>(8),  FIRST_DATA_FILE_ID);
    EXPECT_EQ(raw.value().read<PageId>(12), 1u);
}

// ─── File rollover ────────────────────────────────────────────────────────────

TEST_F(PageDirectoryTest, RollsOverToNextDataFileWhenFull) {
    DiskManager dm;
    // Only testable because max_pages_per_file is a parameter; the real
    // 2^18 would need a quarter of a million allocations.
    auto open_result = ArrayPageDirectory::open(dm, data_dir_, /*max_pages_per_file=*/4);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    const std::vector<std::pair<FileId, PageId>> expected = {
        {1, 0}, {1, 1}, {1, 2}, {1, 3},
        {2, 0}, {2, 1}, {2, 2}, {2, 3},
        {3, 0},
    };

    for (std::size_t i = 0; i < expected.size(); ++i) {
        auto allocated = directory->allocate();
        ASSERT_TRUE(allocated.isOk()) << allocated.error().message;
        EXPECT_EQ(allocated.value().location.file_path,
                  directory->pathForFile(expected[i].first)) << "at allocation " << i;
        EXPECT_EQ(allocated.value().location.page_id, expected[i].second)
            << "at allocation " << i;
    }
}

TEST_F(PageDirectoryTest, RolloverGeometrySurvivesReopen) {
    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir_, /*max_pages_per_file=*/4);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();
        for (int i = 0; i < 9; ++i) {
            ASSERT_TRUE(directory->allocate().isOk());
        }
    }

    // Reopen with the DEFAULT max. The persisted geometry must win, otherwise
    // allocation would resume with 2^18-page files and the layout would tear.
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    auto allocated = directory->allocate();
    ASSERT_TRUE(allocated.isOk()) << allocated.error().message;
    EXPECT_EQ(allocated.value().page_id, 9u);
    EXPECT_EQ(allocated.value().location.file_path, directory->pathForFile(3));
    EXPECT_EQ(allocated.value().location.page_id, 1u);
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
            ASSERT_TRUE(directory->allocate().isOk());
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
                auto allocated = directory->allocate();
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
