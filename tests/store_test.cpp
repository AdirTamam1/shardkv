#include "kvstore/store.hpp"

#include <gtest/gtest.h>

#include <string>
#include <thread>
#include <vector>

using kv::Store;

TEST(StoreTest, EmptyStoreHasNothing) {
    Store s;
    EXPECT_EQ(s.size(), 0u);
    EXPECT_FALSE(s.get("missing").has_value());
}

TEST(StoreTest, PutThenGet) {
    Store s;
    s.put("user:42", "alice");

    auto v = s.get("user:42");
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "alice");
    EXPECT_EQ(s.size(), 1u);
}

TEST(StoreTest, PutOverwrites) {
    Store s;
    s.put("k", "first");
    s.put("k", "second");

    EXPECT_EQ(*s.get("k"), "second");
    EXPECT_EQ(s.size(), 1u);  // overwrite, not insert
}

TEST(StoreTest, EmptyValueIsNotMissing) {
    Store s;
    s.put("k", "");

    auto v = s.get("k");
    ASSERT_TRUE(v.has_value());  // the key exists
    EXPECT_EQ(*v, "");           // and its value is empty
}

TEST(StoreTest, EraseRemovesAndReportsWhetherItDid) {
    Store s;
    s.put("k", "v");

    EXPECT_TRUE(s.erase("k"));
    EXPECT_FALSE(s.get("k").has_value());
    EXPECT_FALSE(s.erase("k"));  // already gone
    EXPECT_EQ(s.size(), 0u);
}

// Not a correctness test on its own - this exists to give TSan something
// to watch. It should also pass, but a clean pass here proves little.
TEST(StoreTest, ConcurrentPutsFromManyThreads) {
    Store s;
    constexpr int kThreads = 8;
    constexpr int kPerThread = 2000;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&s, t] {
            for (int i = 0; i < kPerThread; ++i) {
                s.put("t" + std::to_string(t) + ":" + std::to_string(i), "v");
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(s.size(), static_cast<std::size_t>(kThreads * kPerThread));
}

// Distribution check: hashing must spread keys roughly evenly, or sharding
// buys nothing. Asserts no shard holds more than twice its fair share.
TEST(StoreTest, KeysSpreadAcrossShards) {
    Store s;
    constexpr int kKeys = 100000;

    for (int i = 0; i < kKeys; ++i) {
        s.put("key:" + std::to_string(i), "v");
    }

    ASSERT_EQ(s.size(), static_cast<std::size_t>(kKeys));

    const std::size_t fair = kKeys / s.shard_count();
    std::size_t largest = 0;
    for (std::size_t i = 0; i < s.shard_count(); ++i) {
        largest = std::max(largest, s.shard_size(i));
    }

    EXPECT_LT(largest, fair * 2)
        << "largest shard holds " << largest << ", fair share is " << fair;
}

// The single-mutex baseline: one shard is exactly the step 1 design.
// It must stay correct, since every sharding measurement is taken against it.
TEST(StoreTest, SingleShardBaselineBehavesIdentically) {
    Store s(1);

    EXPECT_EQ(s.shard_count(), 1u);
    s.put("k", "v");
    EXPECT_EQ(*s.get("k"), "v");
    EXPECT_TRUE(s.erase("k"));
    EXPECT_EQ(s.size(), 0u);
}

// The pool path must be indistinguishable from the string path to callers.
// If these differ, the pool is a correctness bug, not an optimisation.
TEST(StoreTest, PooledStoreBehavesLikeUnpooled) {
    Store pooled(4, /*use_pool=*/true);
    Store plain(4, /*use_pool=*/false);

    for (int i = 0; i < 500; ++i) {
        const std::string key = "key:" + std::to_string(i);
        const std::string value = "value:" + std::to_string(i);
        pooled.put(key, value);
        plain.put(key, value);
    }

    for (int i = 0; i < 500; ++i) {
        const std::string key = "key:" + std::to_string(i);
        EXPECT_EQ(pooled.get(key), plain.get(key)) << "mismatch at " << key;
    }

    EXPECT_EQ(pooled.size(), plain.size());
    EXPECT_GT(pooled.pooled_count(), 0u) << "pool path was never taken";
}

TEST(StoreTest, UnpooledStoreUsesNoBlocks) {
    Store s(4, /*use_pool=*/false);
    s.put("k", "v");
    EXPECT_EQ(s.pooled_count(), 0u);
}

// A value longer than one block cannot be pooled and must fall back.
TEST(StoreTest, OversizedValueFallsBackToString) {
    Store s(1, /*use_pool=*/true, /*block_size=*/16, /*blocks_per_shard=*/8);

    const std::string big(100, 'x');
    s.put("big", big);

    EXPECT_EQ(*s.get("big"), big);
    EXPECT_EQ(s.pooled_count(), 0u) << "a 100-byte value must not fit a 16-byte block";
}

// When the pool runs dry, further values take the string path and stay correct.
TEST(StoreTest, PoolExhaustionFallsBackAndStaysCorrect) {
    constexpr std::size_t kBlocks = 4;
    Store s(1, /*use_pool=*/true, /*block_size=*/64, /*blocks_per_shard=*/kBlocks);

    for (int i = 0; i < 20; ++i) {
        s.put("k" + std::to_string(i), "v" + std::to_string(i));
    }

    EXPECT_EQ(s.size(), 20u);
    EXPECT_EQ(s.pooled_count(), kBlocks) << "exactly the available blocks were used";

    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(*s.get("k" + std::to_string(i)), "v" + std::to_string(i));
    }
}

// Overwriting a pooled value must return the old block, not leak it.
TEST(StoreTest, OverwriteReleasesTheOldBlock) {
    Store s(1, /*use_pool=*/true, /*block_size=*/64, /*blocks_per_shard=*/2);

    s.put("k", "first");
    EXPECT_EQ(s.pooled_count(), 1u);

    s.put("k", "second");
    EXPECT_EQ(s.pooled_count(), 1u) << "overwrite leaked a block";
    EXPECT_EQ(*s.get("k"), "second");
}

// Erasing must return the block, or the pool drains over time.
TEST(StoreTest, EraseReturnsBlocksToThePool) {
    constexpr std::size_t kBlocks = 2;
    Store s(1, /*use_pool=*/true, /*block_size=*/64, /*blocks_per_shard=*/kBlocks);

    s.put("a", "1");
    s.put("b", "2");
    EXPECT_EQ(s.pooled_count(), kBlocks);

    // Pool is dry: this one must fall back.
    s.put("c", "3");
    EXPECT_EQ(s.pooled_count(), kBlocks);

    ASSERT_TRUE(s.erase("a"));
    EXPECT_EQ(s.pooled_count(), kBlocks - 1);

    // A freed block is available again.
    s.put("d", "4");
    EXPECT_EQ(s.pooled_count(), kBlocks);
    EXPECT_EQ(*s.get("d"), "4");
}