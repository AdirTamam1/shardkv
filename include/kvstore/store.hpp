#pragma once

#include "shard.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>

namespace kv {

// Routes keys to one of kShards shards by hash. Store itself holds no lock:
// all locking lives inside the shards, so two operations on keys that land on
// different shards never meet.
class Store {
public:
    static constexpr std::size_t kShards = 16;

    Store() = default;

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void put(const std::string& key, const std::string& value);
        // For tests and benchmarks: how many keys landed on one shard.
    std::size_t shard_size(std::size_t i) const;
    std::optional<std::string> get(const std::string& key) const;
    bool erase(const std::string& key);

    // Approximate: summed across shards without a global lock, so the number
    // was never true at any single instant. See decisions.md.
    std::size_t size() const;

private:
    std::size_t index(const std::string& key) const;

    std::array<Shard, kShards> shards_;
};

}  // namespace kv