#include "kvstore/shard.hpp"

#include <gtest/gtest.h>

#include <string>

using kv::Shard;

TEST(ShardTest, EmptyShardHasNothing) {
    Shard s;
    EXPECT_EQ(s.size(), 0u);
    EXPECT_FALSE(s.get("missing").has_value());
}

TEST(ShardTest, PutThenGet) {
    Shard s;
    s.put("k", "v");

    auto v = s.get("k");
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "v");
}

TEST(ShardTest, PutOverwrites) {
    Shard s;
    s.put("k", "first");
    s.put("k", "second");
    
    EXPECT_EQ(*s.get("k"), "second");
    EXPECT_EQ(s.size(), 1u);
}

TEST(ShardTest, EraseReportsWhetherItRemoved) {
    Shard s;
    s.put("k", "v");

    EXPECT_TRUE(s.erase("k"));
    EXPECT_FALSE(s.erase("k"));
    EXPECT_EQ(s.size(), 0u);
}