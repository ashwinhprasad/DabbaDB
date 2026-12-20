// tests/transaction/undo_log_test.cpp
//
// The undo log keeps row before-images in memory and spills to a file past a
// threshold; rollback replays them newest first either way.
#include <gtest/gtest.h>

#include "transaction/transaction.h"

#include <filesystem>
#include <string>
#include <vector>

using namespace transaction;
namespace fs = std::filesystem;

namespace {

UndoRecord record(uint16_t slot, std::string text, bool inserted = false) {
    UndoRecord r;
    r.table = 7;
    r.page = 3;
    r.slot = slot;
    r.offset = static_cast<uint16_t>(100 + slot);
    r.length = static_cast<uint16_t>(text.size());
    r.inserted = inserted;
    for (char c : text) r.bytes.push_back(static_cast<std::byte>(c));
    return r;
}

std::string text(const UndoRecord& r) {
    std::string s;
    for (auto b : r.bytes) s.push_back(static_cast<char>(b));
    return s;
}

class UndoLogTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("dabbadb_undo_test_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        path_ = dir_ / "undo.txn";
    }
    void TearDown() override { fs::remove_all(dir_); }

    std::vector<UndoRecord> replay(UndoLog& log) {
        std::vector<UndoRecord> seen;
        auto result = log.rollback([&](const UndoRecord& r) {
            seen.push_back(r);
            return storage::Result<void>::ok();
        });
        EXPECT_TRUE(result.isOk());
        return seen;
    }

    fs::path dir_, path_;
};

TEST_F(UndoLogTest, RollbackReplaysNewestFirstFromMemory) {
    UndoLog log(1 << 20, path_);
    ASSERT_TRUE(log.append(record(1, "one")).isOk());
    ASSERT_TRUE(log.append(record(2, "two", true)).isOk());
    ASSERT_TRUE(log.append(record(3, "three")).isOk());
    EXPECT_EQ(log.size(), 3u);
    EXPECT_FALSE(log.spilled());

    auto seen = replay(log);
    ASSERT_EQ(seen.size(), 3u);
    EXPECT_EQ(text(seen[0]), "three");
    EXPECT_EQ(text(seen[1]), "two");
    EXPECT_TRUE(seen[1].inserted);
    EXPECT_EQ(text(seen[2]), "one");
    EXPECT_EQ(log.size(), 0u);
    EXPECT_FALSE(fs::exists(path_));
}

TEST_F(UndoLogTest, SpillsPastTheThresholdAndReplaysEverythingInOrder) {
    UndoLog log(256, path_); // tiny: the third record or so overflows it
    std::vector<std::string> expected;
    for (uint16_t i = 0; i < 50; ++i) {
        expected.push_back("row-" + std::to_string(i) + std::string(i, 'x'));
        ASSERT_TRUE(log.append(record(i, expected.back(), i % 3 == 0)).isOk());
        if (i == 0) EXPECT_FALSE(log.spilled());
    }
    EXPECT_TRUE(log.spilled());
    EXPECT_TRUE(fs::exists(path_));
    EXPECT_EQ(log.size(), 50u);

    auto seen = replay(log);
    ASSERT_EQ(seen.size(), 50u);
    for (size_t i = 0; i < seen.size(); ++i) {
        const auto& r = seen[i];
        const uint16_t original = static_cast<uint16_t>(49 - i);
        EXPECT_EQ(text(r), expected[original]);
        EXPECT_EQ(r.slot, original);
        EXPECT_EQ(r.table, 7u);
        EXPECT_EQ(r.page, 3u);
        EXPECT_EQ(r.offset, 100 + original);
        EXPECT_EQ(r.length, expected[original].size());
        EXPECT_EQ(r.inserted, original % 3 == 0);
    }
    EXPECT_FALSE(fs::exists(path_)); // spill file is gone after rollback
    EXPECT_EQ(log.size(), 0u);
}

TEST_F(UndoLogTest, ClearDropsRecordsAndTheSpillFile) {
    UndoLog log(16, path_);
    for (uint16_t i = 0; i < 5; ++i) ASSERT_TRUE(log.append(record(i, "payload")).isOk());
    ASSERT_TRUE(log.spilled());
    log.clear();
    EXPECT_FALSE(fs::exists(path_));
    EXPECT_EQ(log.size(), 0u);
    EXPECT_FALSE(log.spilled());
}

TEST_F(UndoLogTest, DestructorRemovesTheSpillFile) {
    {
        UndoLog log(16, path_);
        for (uint16_t i = 0; i < 5; ++i) ASSERT_TRUE(log.append(record(i, "payload")).isOk());
        ASSERT_TRUE(fs::exists(path_));
    }
    EXPECT_FALSE(fs::exists(path_));
}

TEST_F(UndoLogTest, AFailingApplyStopsAndKeepsTheRemainingRecordsForARetry) {
    for (size_t threshold : {size_t{1 << 20}, size_t{16}}) {
        UndoLog log(threshold, path_);
        for (uint16_t i = 0; i < 4; ++i) ASSERT_TRUE(log.append(record(i, "r" + std::to_string(i))).isOk());

        int calls = 0;
        auto failed = log.rollback([&](const UndoRecord&) {
            if (++calls == 3) return storage::Result<void>::err(storage::Error::writeFailed("disk"));
            return storage::Result<void>::ok();
        });
        ASSERT_TRUE(failed.isErr());
        EXPECT_EQ(log.size(), 2u); // the two applied records are gone; the failed one and its elders stay

        auto seen = replay(log);
        ASSERT_EQ(seen.size(), 2u);
        EXPECT_EQ(text(seen[0]), "r1");
        EXPECT_EQ(text(seen[1]), "r0");
    }
}

TEST_F(UndoLogTest, AnEmptyLogRollsBackToNothing) {
    UndoLog log(16, path_);
    EXPECT_TRUE(replay(log).empty());
}

} // namespace
