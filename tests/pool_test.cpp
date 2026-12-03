#include "kvstore/pool.hpp"
#include <cstring>
#include <gtest/gtest.h>
#include <thread>
#include <set>
#include <vector>

using kv::Pool;

TEST(PoolTest, BlockSizeIsRoundedUpToPointerSize) {
    Pool pool(1, 10);
    EXPECT_GE(pool.block_size(), sizeof(void*));
}

TEST(PoolTest, StartsEmptyAndTracksUse) {
    Pool pool(64, 4);
    EXPECT_EQ(pool.in_use(), 0u);
    EXPECT_EQ(pool.capacity(), 4u);

    void* a = pool.allocate();
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(pool.in_use(), 1u);

    pool.deallocate(a);
    EXPECT_EQ(pool.in_use(), 0u);
}

TEST(PoolTest, BlocksDoNotOverlap) {
    constexpr std::size_t kCount = 100;
    Pool pool(64, kCount);

    std::set<void*> seen;
    for (std::size_t i = 0; i < kCount; ++i) {
        void* p = pool.allocate();
        ASSERT_NE(p, nullptr) << "exhausted after " << i << " blocks";
        EXPECT_TRUE(seen.insert(p).second) << "handed out the same block twice";
    }
}

TEST(PoolTest, ExhaustionReturnsNullptr) {
    Pool pool(64, 2);

    ASSERT_NE(pool.allocate(), nullptr);
    ASSERT_NE(pool.allocate(), nullptr);
    EXPECT_EQ(pool.allocate(), nullptr);
    EXPECT_EQ(pool.in_use(), 2u);
}

TEST(PoolTest, FreedBlocksAreReused) {
    Pool pool(64, 1);

    void* first = pool.allocate();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(pool.allocate(), nullptr);

    pool.deallocate(first);
    void* second = pool.allocate();
    EXPECT_EQ(second, first) << "a freed block should come back";
}

TEST(PoolTest, BlocksAreWritableAndIndependent) {
    constexpr std::size_t kCount = 50;
    Pool pool(sizeof(int), kCount);

    std::vector<int*> blocks;
    for (std::size_t i = 0; i < kCount; ++i) {
        int* p = static_cast<int*>(pool.allocate());
        ASSERT_NE(p, nullptr);
        *p = static_cast<int>(i);
        blocks.push_back(p);
    }

    // Writing to one block must not disturb another.
    for (std::size_t i = 0; i < kCount; ++i) {
        EXPECT_EQ(*blocks[i], static_cast<int>(i));
    }
}

TEST(PoolTest, DeallocateNullptrIsHarmless) {
    Pool pool(64, 2);
    pool.deallocate(nullptr);
    EXPECT_EQ(pool.in_use(), 0u);
}



// Gives TSan something to watch. A clean pass here proves little on its own -
// the real check is this test under -fsanitize=thread in step 6.
TEST(PoolTest, ConcurrentAllocateAndDeallocate) {
    constexpr std::size_t kThreads = 8;
    constexpr std::size_t kPerThread = 5000;
    Pool pool(64, kThreads);

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (std::size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&pool] {
            for (std::size_t i = 0; i < kPerThread; ++i) {
                void* p = pool.allocate();
                if (p != nullptr) {
                    // Write to the block so overlapping hand-outs corrupt
                    // something a sanitizer can see.
                    std::memset(p, 0xAB, 64);
                    pool.deallocate(p);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(pool.in_use(), 0u) << "every allocation was returned";
}