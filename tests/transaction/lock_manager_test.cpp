// tests/transaction/lock_manager_test.cpp
//
// Lock compatibility, upgrades, FIFO waiting, timeouts, cancellation and release.
#include <gtest/gtest.h>

#include "storage/common/latch_tracker.h"
#include "transaction/lock_manager.h"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <set>
#include <vector>
#include <thread>

using namespace transaction;
using namespace std::chrono_literals;

namespace {

constexpr auto SHORT = 50ms;
constexpr auto LONG  = 5s;

const Resource TABLE = Resource::tableLock(1);
const Resource ROW1  = Resource::row(1, 2, 3);
const Resource ROW2  = Resource::row(1, 2, 4);

TEST(LockCompatibility, MatchesTheMultigranularityMatrix) {
    const LockMode modes[] = {LockMode::IS, LockMode::IX, LockMode::S, LockMode::SIX, LockMode::X};
    // Rows and columns in the order IS IX S SIX X.
    const bool expected[5][5] = {
        {true, true, true, true, false},
        {true, true, false, false, false},
        {true, false, true, false, false},
        {true, false, false, false, false},
        {false, false, false, false, false},
    };
    for (int a = 0; a < 5; ++a) {
        for (int b = 0; b < 5; ++b) {
            EXPECT_EQ(LockManager::compatible(modes[a], modes[b]), expected[a][b]) << a << "," << b;
            EXPECT_EQ(LockManager::compatible(modes[a], modes[b]), LockManager::compatible(modes[b], modes[a]));
        }
    }
}

TEST(LockManagerTest, SharedLocksCoexist) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IS, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IS, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, ROW1, LockMode::S, LONG).isOk());
    EXPECT_EQ(locks.lockCount(1), 2u);
    EXPECT_EQ(locks.lockCount(2), 2u);
}

TEST(LockManagerTest, ExclusiveConflictsWithSharedAndTimesOut) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());

    auto blocked = locks.acquire(2, ROW1, LockMode::S, SHORT);
    ASSERT_TRUE(blocked.isErr());
    EXPECT_EQ(blocked.error().code, storage::Error::Code::LockTimeout);
    // A timed-out request leaves nothing behind.
    EXPECT_EQ(locks.lockCount(2), 1u);
    EXPECT_TRUE(locks.waits().empty());

    // A different row is unaffected.
    EXPECT_TRUE(locks.acquire(2, ROW2, LockMode::X, LONG).isOk());
}

TEST(LockManagerTest, RowLocksNeedAnIntentionLockOnTheTable) {
    LockManager locks;
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isErr()); // no table lock at all
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IS, LONG).isOk());
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    EXPECT_TRUE(locks.acquire(1, ROW2, LockMode::X, LONG).isErr()); // IS cannot cover an X row
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());   // upgrades IS -> IX
    EXPECT_TRUE(locks.acquire(1, ROW2, LockMode::X, LONG).isOk());
}

TEST(LockManagerTest, UpgradeWaitsForOtherReadersAndKeepsTheStrongerMode) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, ROW1, LockMode::S, LONG).isOk());

    // S -> X is refused while another transaction still reads the row.
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::X, SHORT).isErr());

    auto upgrade = std::async(std::launch::async, [&] { return locks.acquire(1, ROW1, LockMode::X, LONG); });
    std::this_thread::sleep_for(SHORT);
    locks.releaseAll(2);
    EXPECT_TRUE(upgrade.get().isOk());

    // Re-acquiring a weaker mode neither downgrades nor waits.
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::S, SHORT).isOk());
    ASSERT_TRUE(locks.acquire(3, TABLE, LockMode::IS, LONG).isOk());
    EXPECT_TRUE(locks.acquire(3, ROW1, LockMode::S, SHORT).isErr());
}

TEST(LockManagerTest, SharedPlusIntentionExclusiveCombineToSix) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::S, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    // SIX admits only IS from others.
    EXPECT_TRUE(locks.acquire(2, TABLE, LockMode::IX, SHORT).isErr());
    EXPECT_TRUE(locks.acquire(2, TABLE, LockMode::S, SHORT).isErr());
    EXPECT_TRUE(locks.acquire(2, TABLE, LockMode::IS, SHORT).isOk());
}

TEST(LockManagerTest, WaitersAreServedFirstInFirstOut) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(3, TABLE, LockMode::IX, LONG).isOk());

    std::atomic<int> order{0};
    int second_seen = 0, third_seen = 0;
    std::thread second([&] {
        ASSERT_TRUE(locks.acquire(2, ROW1, LockMode::X, LONG).isOk());
        second_seen = ++order;
        locks.releaseAll(2);
    });
    // Make sure transaction 2 is queued before transaction 3.
    while (locks.waits().empty()) std::this_thread::yield();
    std::thread third([&] {
        ASSERT_TRUE(locks.acquire(3, ROW1, LockMode::X, LONG).isOk());
        third_seen = ++order;
        locks.releaseAll(3);
    });
    while (locks.waits().size() < 2) std::this_thread::yield();

    locks.releaseAll(1);
    second.join();
    third.join();
    EXPECT_EQ(second_seen, 1);
    EXPECT_EQ(third_seen, 2);
}

TEST(LockManagerTest, ASharedRequestDoesNotOvertakeAQueuedWriter) {
    LockManager locks;
    for (TransactionId id : {1, 2, 3}) ASSERT_TRUE(locks.acquire(id, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());

    auto writer = std::async(std::launch::async, [&] { return locks.acquire(2, ROW1, LockMode::X, LONG); });
    while (locks.waits().empty()) std::this_thread::yield();

    // Compatible with the holder, but the writer is ahead of it: no barging.
    EXPECT_TRUE(locks.acquire(3, ROW1, LockMode::S, SHORT).isErr());
    EXPECT_FALSE(locks.tryAcquire(3, ROW1, LockMode::S));

    locks.releaseAll(1);
    EXPECT_TRUE(writer.get().isOk());
}

TEST(LockManagerTest, TryAcquireNeverWaits) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    EXPECT_TRUE(locks.tryAcquire(1, ROW1, LockMode::X));
    EXPECT_FALSE(locks.tryAcquire(2, ROW1, LockMode::S));
    EXPECT_TRUE(locks.tryAcquire(1, ROW1, LockMode::S)); // already held stronger
    EXPECT_FALSE(locks.tryAcquire(1, Resource::row(9, 9, 9), LockMode::S)); // no table lock
}

TEST(LockManagerTest, ReleaseAllFreesEverythingAndWakesWaiters) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW2, LockMode::X, LONG).isOk());
    EXPECT_EQ(locks.lockCount(1), 3u);

    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    auto waiting = std::async(std::launch::async, [&] { return locks.acquire(2, ROW2, LockMode::S, LONG); });
    while (locks.waits().empty()) std::this_thread::yield();
    auto waits = locks.waits();
    ASSERT_EQ(waits.size(), 1u);
    EXPECT_EQ(waits[0].waiter, 2u);
    EXPECT_EQ(waits[0].holder, 1u);
    EXPECT_EQ(waits[0].resource, ROW2);

    locks.releaseAll(1);
    EXPECT_TRUE(waiting.get().isOk());
    EXPECT_EQ(locks.lockCount(1), 0u);
    EXPECT_TRUE(locks.waits().empty());
}

TEST(LockManagerTest, CancelInterruptsABlockedWaitAndRefusesFurtherLocks) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());

    auto start = std::chrono::steady_clock::now();
    auto waiting = std::async(std::launch::async, [&] { return locks.acquire(2, ROW1, LockMode::S, 30s); });
    while (locks.waits().empty()) std::this_thread::yield();
    locks.cancel(2);

    auto result = waiting.get();
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, storage::Error::Code::TransactionAborted);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);

    EXPECT_TRUE(locks.acquire(2, ROW2, LockMode::S, SHORT).isErr());
    EXPECT_FALSE(locks.tryAcquire(2, ROW2, LockMode::S));
    EXPECT_TRUE(locks.waits().empty());

    locks.releaseAll(2); // forgets the cancellation
    EXPECT_EQ(locks.lockCount(2), 0u);
}

TEST(LockManagerTest, TransactionsDoNotConflictWithThemselves) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::X, SHORT).isOk());
    EXPECT_TRUE(locks.acquire(1, ROW1, LockMode::X, SHORT).isOk());
    EXPECT_EQ(locks.lockCount(1), 2u);
}

TEST(LockManagerTest, ManyThreadsContendingOnOneRowAreMutuallyExclusive) {
    LockManager locks;
    int inside = 0, max_inside = 0, entered = 0;
    std::mutex guard;
    std::vector<std::thread> threads;
    for (TransactionId id = 1; id <= 8; ++id) {
        threads.emplace_back([&, id] {
            ASSERT_TRUE(locks.acquire(id, TABLE, LockMode::IX, LONG).isOk());
            ASSERT_TRUE(locks.acquire(id, ROW1, LockMode::X, LONG).isOk());
            {
                std::lock_guard g(guard);
                ++inside; ++entered;
                max_inside = std::max(max_inside, inside);
            }
            std::this_thread::sleep_for(2ms);
            {
                std::lock_guard g(guard);
                --inside;
            }
            locks.releaseAll(id);
        });
    }
    for (auto& t : threads) t.join();
    EXPECT_EQ(entered, 8);
    EXPECT_EQ(max_inside, 1);
}

// ---- additions for predicate pushdown ----------------------------------------

TEST(LockManagerTest, HeldModeReportsWithoutAcquiring) {
    LockManager locks;
    EXPECT_FALSE(locks.heldMode(1, ROW1).has_value());
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    EXPECT_EQ(locks.heldMode(1, ROW1), LockMode::S);
    EXPECT_FALSE(locks.heldMode(2, ROW1).has_value());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());
    EXPECT_EQ(locks.heldMode(1, ROW1), LockMode::X);
    EXPECT_EQ(locks.lockCount(2), 0u); // probing created nothing
}

TEST(LockManagerTest, HeldExclusivelyByOtherIgnoresSelfSharedAndQueuedRequests) {
    LockManager locks;
    for (TransactionId id : {1, 2, 3}) ASSERT_TRUE(locks.acquire(id, TABLE, LockMode::IX, LONG).isOk());
    EXPECT_FALSE(locks.heldExclusivelyByOther(2, ROW1)); // nobody holds it

    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    EXPECT_FALSE(locks.heldExclusivelyByOther(2, ROW1)); // S is not X

    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::X, LONG).isOk());
    EXPECT_TRUE(locks.heldExclusivelyByOther(2, ROW1));
    EXPECT_FALSE(locks.heldExclusivelyByOther(1, ROW1)); // our own X does not count
    EXPECT_FALSE(locks.heldExclusivelyByOther(2, ROW2)); // other rows unaffected

    // A queued X request has not been granted, so it does not count yet.
    auto waiting = std::async(std::launch::async, [&] { return locks.acquire(3, ROW2, LockMode::X, LONG); });
    ASSERT_TRUE(locks.acquire(2, ROW2, LockMode::S, LONG).isOk());
    while (locks.waits().empty()) std::this_thread::yield();
    EXPECT_FALSE(locks.heldExclusivelyByOther(1, ROW2));
    locks.releaseAll(2);
    EXPECT_TRUE(waiting.get().isOk());
    EXPECT_TRUE(locks.heldExclusivelyByOther(1, ROW2));
}

TEST(LockManagerTest, SlotsExclusivelyHeldByOthersIsPerPageAndPerTable) {
    LockManager locks;
    for (TransactionId id : {1, 2}) {
        ASSERT_TRUE(locks.acquire(id, TABLE, LockMode::IX, LONG).isOk());
        ASSERT_TRUE(locks.acquire(id, Resource::tableLock(2), LockMode::IX, LONG).isOk());
    }
    ASSERT_TRUE(locks.acquire(1, Resource::row(1, 2, 0), LockMode::X, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, Resource::row(1, 2, 7), LockMode::X, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, Resource::row(1, 2, 9), LockMode::S, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, Resource::row(1, 3, 1), LockMode::X, LONG).isOk()); // other page
    ASSERT_TRUE(locks.acquire(1, Resource::row(2, 2, 2), LockMode::X, LONG).isOk()); // other table
    ASSERT_TRUE(locks.acquire(2, Resource::row(1, 2, 5), LockMode::X, LONG).isOk());

    EXPECT_EQ(locks.slotsExclusivelyHeldByOthers(2, 1, 2), (std::set<uint16_t>{0, 7}));
    EXPECT_EQ(locks.slotsExclusivelyHeldByOthers(1, 1, 2), (std::set<uint16_t>{5}));
    EXPECT_EQ(locks.slotsExclusivelyHeldByOthers(2, 1, 3), (std::set<uint16_t>{1}));
    EXPECT_TRUE(locks.slotsExclusivelyHeldByOthers(2, 1, 4).empty());
    EXPECT_TRUE(locks.slotsExclusivelyHeldByOthers(2, 9, 2).empty());
}

TEST(LockManagerTest, ReleaseRowFreesOneLockAndWakesWaiters) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(2, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW2, LockMode::S, LONG).isOk());

    auto writer = std::async(std::launch::async, [&] { return locks.acquire(2, ROW1, LockMode::X, LONG); });
    while (locks.waits().empty()) std::this_thread::yield();

    EXPECT_TRUE(locks.releaseRow(1, ROW1));
    EXPECT_TRUE(writer.get().isOk());
    EXPECT_EQ(locks.heldMode(2, ROW1), LockMode::X);
    EXPECT_FALSE(locks.heldMode(1, ROW1).has_value());
    EXPECT_EQ(locks.heldMode(1, ROW2), LockMode::S); // the other row is untouched
    EXPECT_EQ(locks.lockCount(1), 2u);               // table + ROW2
}

TEST(LockManagerTest, ReleaseRowRefusesWhatItShouldNotRelease) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());
    ASSERT_TRUE(locks.acquire(1, ROW1, LockMode::S, LONG).isOk());
    EXPECT_FALSE(locks.releaseRow(2, ROW1));   // not the holder
    EXPECT_FALSE(locks.releaseRow(1, ROW2));   // never held
    EXPECT_FALSE(locks.releaseRow(1, TABLE));  // only rows may be released early
    EXPECT_EQ(locks.heldMode(1, TABLE), LockMode::IX);
    EXPECT_EQ(locks.heldMode(1, ROW1), LockMode::S);
    EXPECT_TRUE(locks.releaseRow(1, ROW1));
    EXPECT_FALSE(locks.releaseRow(1, ROW1));   // already gone
    EXPECT_EQ(locks.lockCount(1), 1u);
}

class LatchDisciplineTest : public ::testing::Test {
protected:
    void SetUp() override {
        storage::latch_tracker::abortOnViolation() = false;
        storage::latch_tracker::violationCount()   = 0;
    }
    void TearDown() override {
        while (storage::latch_tracker::latchesHeld() > 0) storage::latch_tracker::latchReleased();
#ifndef NDEBUG
        storage::latch_tracker::abortOnViolation() = true;
#endif
    }
};

TEST_F(LatchDisciplineTest, BlockingAcquireWhileLatchedIsFlaggedButTryAcquireIsNot) {
    LockManager locks;
    ASSERT_TRUE(locks.acquire(1, TABLE, LockMode::IX, LONG).isOk());

    storage::latch_tracker::latchAcquired(); // stands in for a held page guard
    EXPECT_TRUE(locks.tryAcquire(1, ROW1, LockMode::X));
    (void)locks.heldMode(1, ROW1);
    (void)locks.slotsExclusivelyHeldByOthers(1, 1, 2);
    EXPECT_EQ(storage::latch_tracker::violationCount().load(), 0u);

    (void)locks.acquire(1, ROW2, LockMode::X, SHORT);
    EXPECT_EQ(storage::latch_tracker::violationCount().load(), 1u);

    storage::latch_tracker::latchReleased();
    EXPECT_TRUE(locks.acquire(1, Resource::row(1, 2, 5), LockMode::X, SHORT).isOk());
    EXPECT_EQ(storage::latch_tracker::violationCount().load(), 1u);
}

} // namespace
