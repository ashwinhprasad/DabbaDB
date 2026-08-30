// tests/storage/disk_manager_test.cpp
#include <gtest/gtest.h>
#include "storage/disk/disk_manager.h"

#include <filesystem>
#include <cstring>

using namespace storage;
namespace fs = std::filesystem;

// ─── Fixture ─────────────────────────────────────────────────────────────────

class DiskManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_  = fs::temp_directory_path() / "dabbadb_tests";
        test_file_ = test_dir_ / "test.db";
        fs::create_directories(test_dir_);
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    fs::path     test_dir_;
    fs::path     test_file_;
    DiskManager  dm_;
};

// ─── Write then Read roundtrip ────────────────────────────────────────────────

TEST_F(DiskManagerTest, WriteAndReadRoundtrip) {
    Page write_page;
    // Write a recognisable pattern into the page
    for (std::size_t i = 0; i < PAGE_SIZE; ++i) {
        write_page.raw()[i] = static_cast<std::byte>(i % 256);
    }

    auto write_result = dm_.writePage(test_file_, 0, write_page);
    ASSERT_TRUE(write_result.isOk()) << write_result.error().message;

    auto read_result = dm_.readPage(test_file_, 0);
    ASSERT_TRUE(read_result.isOk()) << read_result.error().message;

    const Page& read_page = read_result.value();
    EXPECT_EQ(std::memcmp(write_page.raw(), read_page.raw(), PAGE_SIZE), 0);
}

// ─── Multiple pages ───────────────────────────────────────────────────────────

TEST_F(DiskManagerTest, MultiplePagesSeparateOffsets) {
    Page page0, page1;
    page0.write<uint32_t>(0, 0xDEADBEEF);
    page1.write<uint32_t>(0, 0xCAFEBABE);

    ASSERT_TRUE(dm_.writePage(test_file_, 0, page0).isOk());
    ASSERT_TRUE(dm_.writePage(test_file_, 1, page1).isOk());

    auto r0 = dm_.readPage(test_file_, 0);
    auto r1 = dm_.readPage(test_file_, 1);

    ASSERT_TRUE(r0.isOk());
    ASSERT_TRUE(r1.isOk());

    EXPECT_EQ(r0.value().read<uint32_t>(0), 0xDEADBEEF);
    EXPECT_EQ(r1.value().read<uint32_t>(0), 0xCAFEBABE);
}

// ─── Out-of-bounds read ───────────────────────────────────────────────────────

TEST_F(DiskManagerTest, ReadNonExistentPageReturnsError) {
    // Write only page 0 so page 1 doesn't exist
    ASSERT_TRUE(dm_.writePage(test_file_, 0, Page{}).isOk());

    auto result = dm_.readPage(test_file_, 5);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidPageNumber);
}

// ─── File creation ────────────────────────────────────────────────────────────

TEST_F(DiskManagerTest, CreatesFileAndDirectoriesIfMissing) {
    auto deep_path = test_dir_ / "a" / "b" / "c" / "data.db";
    ASSERT_FALSE(fs::exists(deep_path));

    auto result = dm_.writePage(deep_path, 0, Page{});
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_TRUE(fs::exists(deep_path));
}

// ─── Overwrite a page ─────────────────────────────────────────────────────────

TEST_F(DiskManagerTest, OverwritePagePreservesNeighbours) {
    Page original, neighbour;
    original.write<uint32_t>(0,  0x11111111);
    neighbour.write<uint32_t>(0, 0x22222222);

    ASSERT_TRUE(dm_.writePage(test_file_, 0, original).isOk());
    ASSERT_TRUE(dm_.writePage(test_file_, 1, neighbour).isOk());

    // Overwrite page 0 with new content
    Page updated;
    updated.write<uint32_t>(0, 0x33333333);
    ASSERT_TRUE(dm_.writePage(test_file_, 0, updated).isOk());

    // Page 0 should be updated, page 1 untouched
    EXPECT_EQ(dm_.readPage(test_file_, 0).value().read<uint32_t>(0), 0x33333333);
    EXPECT_EQ(dm_.readPage(test_file_, 1).value().read<uint32_t>(0), 0x22222222);
}

// ─── Typed read/write helpers ─────────────────────────────────────────────────

TEST_F(DiskManagerTest, PageTypedReadWriteHelpers) {
    Page page;
    page.write<uint64_t>(0,    0xDEADC0DEBEEF1234ULL);
    page.write<uint32_t>(8,    42);
    page.write<uint8_t> (12,   0xFF);

    ASSERT_TRUE(dm_.writePage(test_file_, 0, page).isOk());
    auto result = dm_.readPage(test_file_, 0);
    ASSERT_TRUE(result.isOk());

    const auto& p = result.value();
    EXPECT_EQ(p.read<uint64_t>(0),  0xDEADC0DEBEEF1234ULL);
    EXPECT_EQ(p.read<uint32_t>(8),  42u);
    EXPECT_EQ(p.read<uint8_t> (12), 0xFF);
}