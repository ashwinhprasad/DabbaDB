// tests/storage/buffer_pool_manager_test.cpp
#include <gtest/gtest.h>
#include "storage/page_directory/array_page_directory.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"

#include "fake_page_directory.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace storage;
namespace fs = std::filesystem;

namespace {
constexpr BufferPoolManager::Duration NO_FLUSHER{0};
using SteadyClock = std::chrono::steady_clock;
} // namespace

// ─── Fixture ─────────────────────────────────────────────────────────────────

class BufferPoolManagerTest : public ::testing::Test {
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

    // Allocates a page, stamps a value at offset 0, and returns its id.
    LogicalPageId makePage(BufferPoolManager& bpm, uint32_t value) {
        auto result = bpm.newPage("data");
        EXPECT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        const LogicalPageId page_id = guard.pageId();
        guard.mutablePage().write<uint32_t>(0, value);
        return page_id;
    }

    fs::path                           test_dir_;
    fs::path                           data_file_;
    DiskManager                        dm_;
    std::unique_ptr<FakePageDirectory> directory_;
};

// ─── Basic fetch ──────────────────────────────────────────────────────────────

TEST_F(BufferPoolManagerTest, NewPageThenFetchReadRoundtrip) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

    const LogicalPageId page_id = makePage(bpm, 0xCAFEBABE);

    auto result = bpm.fetchRead(page_id);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    auto guard = result.take();
    EXPECT_EQ(guard.pageId(), page_id);
    EXPECT_EQ(guard.page().read<uint32_t>(0), 0xCAFEBABEu);
}

TEST_F(BufferPoolManagerTest, FetchUnknownPageReturnsError) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

    auto result = bpm.fetchRead(42);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidLogicalPageId);
}

TEST_F(BufferPoolManagerTest, HitDoesNotTouchDisk) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);

    const LogicalPageId page_id = makePage(bpm, 7);
    const uint64_t misses_after_alloc = bpm.stats().misses;

    for (int i = 0; i < 3; ++i) {
        auto result = bpm.fetchRead(page_id);
        ASSERT_TRUE(result.isOk()) << result.error().message;
    }

    EXPECT_EQ(bpm.stats().misses, misses_after_alloc) << "a resident page was re-read";
    EXPECT_GE(bpm.stats().hits, 3u);
}

// ─── Pinning and eviction ─────────────────────────────────────────────────────

TEST_F(BufferPoolManagerTest, PinPreventsEviction) {
    BufferPoolManager bpm(2, dm_, *directory_, NO_FLUSHER);

    auto first_result = bpm.newPage("data");
    ASSERT_TRUE(first_result.isOk()) << first_result.error().message;
    auto first = first_result.take();

    auto second_result = bpm.newPage("data");
    ASSERT_TRUE(second_result.isOk()) << second_result.error().message;
    auto second = second_result.take();

    // Both frames pinned: there is nothing left to evict.
    auto blocked = bpm.newPage("data");
    ASSERT_TRUE(blocked.isErr());
    EXPECT_EQ(blocked.error().code, Error::Code::BufferPoolFull);

    first.drop();

    auto after = bpm.newPage("data");
    EXPECT_TRUE(after.isOk()) << after.error().message;
}

TEST_F(BufferPoolManagerTest, EvictionWritesBackDirtyPage) {
    BufferPoolManager bpm(1, dm_, *directory_, NO_FLUSHER);

    const LogicalPageId first_id = makePage(bpm, 0x11111111);

    // Forces the single frame to be evicted, writing the dirty page back.
    auto forced = bpm.newPage("data");
    ASSERT_TRUE(forced.isOk()) << forced.error().message;
    forced.take().drop();

    EXPECT_GE(bpm.stats().evictions, 1u);
    EXPECT_GE(bpm.stats().dirty_writebacks, 1u);

    // The evicted content must be readable back through the pool...
    auto refetched = bpm.fetchRead(first_id);
    ASSERT_TRUE(refetched.isOk()) << refetched.error().message;
    EXPECT_EQ(refetched.take().page().read<uint32_t>(0), 0x11111111u);
}

TEST_F(BufferPoolManagerTest, ClockGivesSecondChance) {
    BufferPoolManager bpm(3, dm_, *directory_, NO_FLUSHER);

    const LogicalPageId a = makePage(bpm, 0xAAAAAAAA);
    const LogicalPageId b = makePage(bpm, 0xBBBBBBBB);
    const LogicalPageId c = makePage(bpm, 0xCCCCCCCC);
    ASSERT_TRUE(bpm.flushAll().isOk());

    // Re-touch A so its reference bit is set again; B's is now the stale one.
    {
        auto touched = bpm.fetchRead(a);
        ASSERT_TRUE(touched.isOk()) << touched.error().message;
    }

    const uint64_t misses_before = bpm.stats().misses;

    auto fourth = bpm.newPage("data"); // must evict somebody
    ASSERT_TRUE(fourth.isOk()) << fourth.error().message;
    fourth.take().drop();
    ASSERT_GE(bpm.stats().evictions, 1u);

    // A was given a second chance, so it should still be resident: fetching it
    // must not cost another miss.
    auto a_again = bpm.fetchRead(a);
    ASSERT_TRUE(a_again.isOk()) << a_again.error().message;
    EXPECT_EQ(a_again.take().page().read<uint32_t>(0), 0xAAAAAAAAu);
    EXPECT_EQ(bpm.stats().misses, misses_before + 1)
        << "the re-touched page A was evicted instead of being given a second chance";

    // And C is untouched either way.
    auto c_again = bpm.fetchRead(c);
    ASSERT_TRUE(c_again.isOk()) << c_again.error().message;
    EXPECT_EQ(c_again.take().page().read<uint32_t>(0), 0xCCCCCCCCu);
    (void)b;
}

TEST_F(BufferPoolManagerTest, LoadFailureReleasesFrame) {
    BufferPoolManager bpm(2, dm_, *directory_, NO_FLUSHER);

    const LogicalPageId first_id  = makePage(bpm, 1);
    const LogicalPageId second_id = makePage(bpm, 2);
    ASSERT_TRUE(bpm.flushAll().isOk());

    // Evict first_id from the pool so the following fetch is a cache miss and
    // must call resolve() — without this the hit path returns early and the
    // fault injection has no effect.
    { auto tmp = bpm.newPage("data"); ASSERT_TRUE(tmp.isOk()); tmp.take().drop(); }

    directory_->failNextResolve();
    auto failed = bpm.fetchRead(first_id);
    ASSERT_TRUE(failed.isErr());

    // The pool must still have its full complement of usable frames — a failed
    // load that leaked a pinned frame would show up here.
    auto a = bpm.fetchRead(first_id);
    ASSERT_TRUE(a.isOk()) << a.error().message;
    auto b = bpm.fetchRead(second_id);
    ASSERT_TRUE(b.isOk()) << b.error().message;
}

// ─── Durability ───────────────────────────────────────────────────────────────

TEST_F(BufferPoolManagerTest, DestructorFlushesDirtyPages) {
    {
        BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);
        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        guard.mutablePage().write<uint32_t>(0, 0xFEEDFACE);
    } // destructor must flush

    DiskManager verifier;
    auto page = verifier.readPage(data_file_, 0);
    ASSERT_TRUE(page.isOk()) << page.error().message;
    EXPECT_EQ(page.value().read<uint32_t>(0), 0xFEEDFACEu);
}

TEST_F(BufferPoolManagerTest, BackgroundFlusherPersistsWithoutExplicitFlush) {
    BufferPoolManager bpm(4, dm_, *directory_, BufferPoolManager::Duration{20});

    {
        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        guard.mutablePage().write<uint32_t>(0, 0xABCDEF01);
    } // guard dropped; nothing explicitly flushed

    // Poll for observable progress rather than sleeping a fixed amount.
    const auto deadline = SteadyClock::now() + std::chrono::seconds(5);
    bool       landed   = false;
    while (SteadyClock::now() < deadline) {
        DiskManager verifier;
        auto        page = verifier.readPage(data_file_, 0);
        if (page.isOk() && page.value().read<uint32_t>(0) == 0xABCDEF01u) {
            landed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(landed) << "the background flusher never wrote the dirty page";
    EXPECT_FALSE(bpm.lastFlushError().has_value())
        << bpm.lastFlushError()->message;
}

TEST_F(BufferPoolManagerTest, FlusherShutdownIsPrompt) {
    // A ten-second interval: if shutdown waited for the next tick instead of
    // being signalled, this would take ten seconds. This test is what stops
    // someone "simplifying" the condition variable back into a sleep loop.
    const auto start = SteadyClock::now();
    {
        BufferPoolManager bpm(4, dm_, *directory_, BufferPoolManager::Duration{10000});
        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        result.take().drop();
    }
    const auto elapsed = SteadyClock::now() - start;

    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 1000)
        << "destruction waited for a flush tick instead of signalling the thread";
}

// ─── Concurrency ──────────────────────────────────────────────────────────────

TEST_F(BufferPoolManagerTest, ConcurrentReadersOnSamePage) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);
    const LogicalPageId page_id = makePage(bpm, 99);
    ASSERT_TRUE(bpm.flushAll().isOk());

    constexpr int    THREADS = 8;
    std::atomic<int> concurrent{0};
    std::atomic<int> peak{0};
    std::atomic<int> failures{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&] {
            auto result = bpm.fetchRead(page_id);
            if (result.isErr()) {
                failures.fetch_add(1);
                return;
            }
            auto guard = result.take();

            const int now = concurrent.fetch_add(1) + 1;
            int       observed = peak.load();
            while (now > observed && !peak.compare_exchange_weak(observed, now)) {
                // retry
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            concurrent.fetch_sub(1);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(failures.load(), 0);
    EXPECT_GT(peak.load(), 1) << "read guards serialised; the latch is not shared";
}

TEST_F(BufferPoolManagerTest, WritersAreMutuallyExclusive) {
    BufferPoolManager bpm(4, dm_, *directory_, NO_FLUSHER);
    const LogicalPageId page_id = makePage(bpm, 0);
    ASSERT_TRUE(bpm.flushAll().isOk());

    constexpr int THREADS    = 8;
    constexpr int INCREMENTS = 500;
    std::atomic<int> failures{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < INCREMENTS; ++i) {
                auto result = bpm.fetchWrite(page_id);
                if (result.isErr()) {
                    failures.fetch_add(1);
                    return;
                }
                auto           guard = result.take();
                const uint32_t value = guard.page().read<uint32_t>(0);
                std::this_thread::yield(); // widen the window for a lost update
                guard.mutablePage().write<uint32_t>(0, value + 1);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    ASSERT_EQ(failures.load(), 0);

    auto result = bpm.fetchRead(page_id);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.take().page().read<uint32_t>(0),
              static_cast<uint32_t>(THREADS * INCREMENTS))
        << "an update was lost; write guards are not mutually exclusive";
}

TEST_F(BufferPoolManagerTest, ConcurrencySmokeTestUnderPressure) {
    // More pages than frames, more threads than frames: constant eviction
    // pressure with the background flusher running.
    constexpr int PAGES   = 40;
    constexpr int THREADS = 8;
    constexpr int OPS     = 1000;

    BufferPoolManager bpm(8, dm_, *directory_, BufferPoolManager::Duration{5});

    std::vector<LogicalPageId> page_ids;
    for (int i = 0; i < PAGES; ++i) {
        auto result = bpm.newPage("data");
        ASSERT_TRUE(result.isOk()) << result.error().message;
        auto guard = result.take();
        page_ids.push_back(guard.pageId());
        // Stamp {page_id, checksum} so a torn or misdirected write is visible.
        guard.mutablePage().write<uint32_t>(0, guard.pageId());
        guard.mutablePage().write<uint32_t>(4, guard.pageId() * 2654435761u);
    }
    ASSERT_TRUE(bpm.flushAll().isOk());

    // A watchdog, so a deadlock fails the run instead of hanging CI forever.
    std::atomic<bool> finished{false};
    std::thread watchdog([&] {
        const auto deadline = SteadyClock::now() + std::chrono::seconds(30);
        while (!finished.load()) {
            if (SteadyClock::now() > deadline) {
                std::fprintf(stderr, "BufferPoolManager concurrency test deadlocked\n");
                std::abort();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    std::mutex               failure_mutex;
    std::vector<std::string> failures;

    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937                    rng(static_cast<uint32_t>(t) + 1);
            std::uniform_int_distribution<> page_dist(0, PAGES - 1);
            std::uniform_int_distribution<> op_dist(0, 9);

            for (int i = 0; i < OPS; ++i) {
                const LogicalPageId page_id = page_ids[page_dist(rng)];

                if (op_dist(rng) < 3) { // 30% writes
                    auto result = bpm.fetchWrite(page_id);
                    if (result.isErr()) {
                        // BufferPoolFull is a legitimate outcome under pressure:
                        // retry rather than counting it as a failure.
                        if (result.error().code != Error::Code::BufferPoolFull) {
                            std::lock_guard<std::mutex> lock(failure_mutex);
                            failures.push_back("write: " + result.error().message);
                        }
                        continue;
                    }
                    auto guard = result.take();
                    guard.mutablePage().write<uint32_t>(8, static_cast<uint32_t>(i));
                } else {
                    auto result = bpm.fetchRead(page_id);
                    if (result.isErr()) {
                        if (result.error().code != Error::Code::BufferPoolFull) {
                            std::lock_guard<std::mutex> lock(failure_mutex);
                            failures.push_back("read: " + result.error().message);
                        }
                        continue;
                    }
                    auto guard = result.take();
                    const uint32_t stamped  = guard.page().read<uint32_t>(0);
                    const uint32_t checksum = guard.page().read<uint32_t>(4);
                    if (stamped != page_id || checksum != page_id * 2654435761u) {
                        std::lock_guard<std::mutex> lock(failure_mutex);
                        failures.push_back("page " + std::to_string(page_id)
                                           + " read back stamp "
                                           + std::to_string(stamped));
                    }
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    finished.store(true);
    watchdog.join();

    std::lock_guard<std::mutex> lock(failure_mutex);
    EXPECT_TRUE(failures.empty()) << failures.size() << " failures, first: "
                                  << (failures.empty() ? "" : failures.front());
}

// ─── Integration with the real directory ──────────────────────────────────────

TEST_F(BufferPoolManagerTest, WorksOverArrayPageDirectory) {
    const fs::path data_dir = test_dir_ / "db";
    std::vector<LogicalPageId> ids;

    {
        DiskManager dm;
        auto open_result = ArrayPageDirectory::open(dm, data_dir, /*max_pages_per_file=*/4);
        ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
        auto directory = open_result.take();

        BufferPoolManager bpm(2, dm, *directory, NO_FLUSHER);

        // More pages than frames, so eviction happens; and enough to fill
        // multiple named files (max_pages_per_file=4 each), so a multi-file
        // directory is exercised too.
        for (uint32_t i = 0; i < 10; ++i) {
            const std::string file_name = "data" + std::to_string(i / 4);
            auto result = bpm.newPage(file_name);
            ASSERT_TRUE(result.isOk()) << result.error().message;
            auto guard = result.take();
            ids.push_back(guard.pageId());
            guard.mutablePage().write<uint32_t>(0, 0x1000 + i);
        }
        ASSERT_TRUE(bpm.flushAll().isOk());
    }

    // Reopen everything from scratch and read it all back.
    DiskManager dm;
    auto open_result = ArrayPageDirectory::open(dm, data_dir);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;
    auto directory = open_result.take();

    BufferPoolManager bpm(2, dm, *directory, NO_FLUSHER);
    for (uint32_t i = 0; i < ids.size(); ++i) {
        auto result = bpm.fetchRead(ids[i]);
        ASSERT_TRUE(result.isOk()) << result.error().message;
        EXPECT_EQ(result.take().page().read<uint32_t>(0), 0x1000 + i);
    }

    // All three named files really exist (10 pages / 4 per file).
    EXPECT_TRUE(fs::exists(data_dir / "data0.dbb"));
    EXPECT_TRUE(fs::exists(data_dir / "data1.dbb"));
    EXPECT_TRUE(fs::exists(data_dir / "data2.dbb"));
}
