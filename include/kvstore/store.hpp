#pragma once

#include "kvstore/pool.hpp"
#include "kvstore/shard.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kv {

// Routes keys to one of n shards by hash. Store itself holds no lock: all
// locking lives inside the shards, so two operations on keys that land on
// different shards never meet.
//
// Both knobs exist so the baseline stays in the tree: shard_count == 1 is the
// single-mutex design from step 1, and use_pool == false is new/delete.
class Store {
public:
    static constexpr std::size_t kDefaultShards = 16;
    static constexpr std::size_t kDefaultBlockSize = 256;
    static constexpr std::size_t kDefaultBlocksPerShard = 4096;

    explicit Store(std::size_t shard_count = kDefaultShards,
                   bool use_pool = false,
                   std::size_t block_size = kDefaultBlockSize,
                   std::size_t blocks_per_shard = kDefaultBlocksPerShard);

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void put(const std::string& key, const std::string& value);
    std::optional<std::string> get(const std::string& key) const;
    bool erase(const std::string& key);

    // Approximate: summed across shards without a global lock, so the number
    // was never true at any single instant. See decisions.md.
    std::size_t size() const;

    std::size_t shard_count() const { return shards_.size(); }
    std::size_t shard_size(std::size_t i) const;

    // How many values took the pool path, summed across shards. A benchmark
    // that shows no difference should check this is not zero.
    std::size_t pooled_count() const;

private:
    std::size_t index(const std::string& key) const;

    // One pool per shard, so allocation contends no more than the shard does.
    // Empty when use_pool is false.
    std::vector<std::unique_ptr<Pool>> pools_;

    // Shard is neither copyable nor movable, so the vector holds pointers.
    std::vector<std::unique_ptr<Shard>> shards_;
};

}  // namespace kv