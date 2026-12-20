// tests/storage/page_guard_test.cpp
#include <gtest/gtest.h>
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/buffer_pool/page_guard.h"
#include "storage/common/latch_tracker.h"

#include "fake_page_directory.h"

#include <chrono>
#include <filesystem>
#include <utility>

using namespace storage;
namespace fs = std::filesystem;

namespace {
constexpr BufferPoolManager::Duration NO_FLUSHER{0};
} // namespace

// ─── Fixture ─────────────────────────────────────────────────────────────────

class PageGuardTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_tests";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);
        data_file_ = test_dir_ / "data.dbb";
        directory_ = std::make_unique<FakePageDirectory>(data_file_);
    }

    void TearDown() override {
        directory_.reset();
        fs::remove_all(test_dir_);
    }

    fs::path                           test_dir_;
    fs::path                           data_file_;
    DiskManager                        dm_;
    std::unique_ptr<FakePageDirectory> directory_;
};

// ─── Invalid / moved-from state ───────────────────────────────────────────────

TEST_F(PageGuardTest, DefaultConstructedGuardIsInvalid) {
    ReadPageGuard  read_guard;
    WritePageGuard write_guard;

    EXPECT_FALSE(read_guard.isValid());
    EXPECT_FALSE(write_guard.isValid());
    EXPECT_EQ(read_guard.pageId(),  INVALID_LOGICAL_PAGE_ID);
    EXPECT_EQ(write_guard.pageId(), INVALID_LOGICAL_PAGE_ID);

    // Dropping an invalid guard must be a harmless no-op, not a crash.
    read_guard.drop();
    write_guard.drop();
}

TEST_F(PageGuardTest, DropIsIdempotent) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

    auto result = bpm.newPage("data");
    ASSERT_TRUE(result.isOk()) << result.error().message;
    auto guard = result.take();

    guard.drop();
    EXPECT_FALSE(guard.isValid());
    guard.drop(); // second drop must not double-unlock or double-unpin
    EXPECT_FALSE(guard.isValid());
}

TEST_F(PageGuardTest, MoveConstructionTransfersOwnership) {
    // A single-frame pool: if the moved-from guard also released, or if the
    // destination failed to, the pin accounting below would be wrong.
    BufferPoolManager bpm(1, dm_, *directory_, NO_FLUSHER);

    auto result = bpm.newPage("data");
    ASSERT_TRUE(result.isOk()) << result.error().message;
    auto original = result.take();
    const LogicalPageId page_id = original.pageId();

    WritePageGuard moved(std::move(original));

    EXPECT_FALSE(original.isValid());
    EXPECT_TRUE(moved.isValid());
    EXPECT_EQ(moved.pageId(), page_id);

    // The one frame is still pinned by `moved`, so nothing can be evicted.
    auto blocked = bpm.newPage("data");
    ASSERT_TRUE(blocked.isErr());
    EXPECT_EQ(blocked.error().code, Error::Code::BufferPoolFull);

    moved.drop();

    // Exactly one release happened, so the frame is now reusable.
    auto after = bpm.newPage("data");
    EXPECT_TRUE(after.isOk()) << after.error().message;
}

TEST_F(PageGuardTest, MoveAssignmentDropsPrevious) {
    BufferPoolManager bpm(2, dm_, *directory_, NO_FLUSHER);

    auto first_result = bpm.newPage("data");
    ASSERT_TRUE(first_result.isOk()) << first_result.error().message;
    auto first = first_result.take();

    auto second_result = bpm.newPage("data");
    ASSERT_TRUE(second_result.isOk()) << second_result.error().message;
    auto second = second_result.take();
    const LogicalPageId second_id = second.pageId();

    // Both frames are pinned right now.
    auto blocked = bpm.newPage("data");
    ASSERT_TRUE(blocked.isErr());
    EXPECT_EQ(blocked.error().code, Error::Code::BufferPoolFull);

    // Assigning over `first` must release the page it was holding.
    first = std::move(second);
    EXPECT_TRUE(first.isValid());
    EXPECT_EQ(first.pageId(), second_id);
    EXPECT_FALSE(second.isValid());

    auto after = bpm.newPage("data");
    EXPECT_TRUE(after.isOk()) << after.error().message;
}

TEST_F(PageGuardTest, SelfMoveAssignmentIsSafe) {
    BufferPoolManager bpm(2, dm_, *directory_, NO_FLUSHER);

    auto result = bpm.newPage("data");
    ASSERT_TRUE(result.isOk()) << result.error().message;
    auto guard = result.take();
    const LogicalPageId page_id = guard.pageId();

    // Must not release the latch we still own.
    WritePageGuard& alias = guard;
    guard = std::move(alias);

    EXPECT_TRUE(guard.isValid());
    EXPECT_EQ(guard.pageId(), page_id);
    guard.mutablePage().write<uint32_t>(0, 0x5A5A5A5A);
    EXPECT_EQ(guard.page().read<uint32_t>(0), 0x5A5A5A5Au);
}

// ─── Dirty tracking ───────────────────────────────────────────────────────────

TEST_F(PageGuardTest, MutablePageMarksDirtyAndPersists) {
    {
        BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        guard.mutablePage().write<uint32_t>(0, 0xDEADBEEF);
        guard.drop();

        ASSERT_TRUE(bpm.flushAll().isOk());
    }

    // Verify through a completely separate DiskManager, so we are reading the
    // file rather than a cached buffer.
    DiskManager verifier;
    auto page = verifier.readPage(data_file_, 0);
    ASSERT_TRUE(page.isOk()) << page.error().message;
    EXPECT_EQ(page.value().read<uint32_t>(0), 0xDEADBEEFu);
}

TEST_F(PageGuardTest, ReadingThroughWriteGuardDoesNotDirty) {
    BufferPoolManager bpm(1, dm_, *directory_, NO_FLUSHER);

    {
        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        guard.mutablePage().write<uint32_t>(0, 1);
    }
    ASSERT_TRUE(bpm.flushAll().isOk());

    const uint64_t writebacks_before = bpm.stats().dirty_writebacks;

    // Re-fetch and only READ through the write guard, then force an eviction.
    {
        auto result = bpm.fetchWrite(0);
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        EXPECT_EQ(guard.page().read<uint32_t>(0), 1u);
    }

    auto forced = bpm.newPage("data"); // evicts the single frame
    ASSERT_TRUE(forced.isOk()) << forced.error().message;
    forced.take().drop();

    EXPECT_EQ(bpm.stats().dirty_writebacks, writebacks_before)
        << "page() alone must not mark the frame dirty";
}

// ─── Result interaction ───────────────────────────────────────────────────────

TEST_F(PageGuardTest, ResultTakeYieldsWorkingGuard) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

    // The take()-not-value() idiom: guards are move-only, and value() returns a
    // const reference that cannot yield ownership. Binding the Result to a named
    // local first is what keeps take()'s T&& from dangling.
    auto result = bpm.newPage("data");
    ASSERT_TRUE(result.isOk()) << result.error().message;
    auto guard = result.take();

    ASSERT_TRUE(guard.isValid());
    guard.mutablePage().write<uint64_t>(16, 0x1234567890ABCDEFULL);
    EXPECT_EQ(guard.page().read<uint64_t>(16), 0x1234567890ABCDEFULL);
}

// ─── Latch tracking ──────────────────────────────────────────────────────────

TEST_F(PageGuardTest, GuardsAreCountedByTheLatchTracker) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);
    ASSERT_EQ(latch_tracker::latchesHeld(), 0);

    auto created = bpm.newPage("data");
    ASSERT_TRUE(created.isOk()) << created.error().message;
    auto write_guard = created.take();
    const LogicalPageId page_id = write_guard.pageId();
    EXPECT_EQ(latch_tracker::latchesHeld(), 1);

    WritePageGuard moved(std::move(write_guard)); // a move transfers, it does not add
    EXPECT_EQ(latch_tracker::latchesHeld(), 1);
    moved.drop();
    EXPECT_EQ(latch_tracker::latchesHeld(), 0);

    {
        auto fetched = bpm.fetchRead(page_id);
        ASSERT_TRUE(fetched.isOk());
        auto read_guard = fetched.take();
        EXPECT_EQ(latch_tracker::latchesHeld(), 1);
        read_guard.drop();
        read_guard.drop(); // idempotent
        EXPECT_EQ(latch_tracker::latchesHeld(), 0);
    }
    EXPECT_EQ(latch_tracker::latchesHeld(), 0);
}
