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