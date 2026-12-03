#include "kvstore/store.hpp"

#include <functional>
#include <stdexcept>

namespace kv {

Store::Store(std::size_t shard_count, bool use_pool, std::size_t block_size,
             std::size_t blocks_per_shard) {
    if (shard_count == 0) {
        throw std::invalid_argument("shard_count must be at least 1");
    }

    shards_.reserve(shard_count);
    if (use_pool) {
        pools_.reserve(shard_count);
    }

    for (std::size_t i = 0; i < shard_count; ++i) {
        Pool* pool = nullptr;
        if (use_pool) {
            pools_.push_back(std::make_unique<Pool>(block_size, blocks_per_shard));
            pool = pools_.back().get();
        }
        shards_.push_back(std::make_unique<Shard>(pool));
    }
}

std::size_t Store::index(const std::string& key) const {
    return std::hash<std::string>{}(key) % shards_.size();
}

void Store::put(const std::string& key, const std::string& value) {
    shards_[index(key)]->put(key, value);
}

std::optional<std::string> Store::get(const std::string& key) const {
    return shards_[index(key)]->get(key);
}

bool Store::erase(const std::string& key) {
    return shards_[index(key)]->erase(key);
}

std::size_t Store::size() const {
    std::size_t total = 0;
    for (const auto& shard : shards_) {
        total += shard->size();
    }
    return total;
}

std::size_t Store::shard_size(std::size_t i) const {
    return shards_[i]->size();
}

std::size_t Store::pooled_count() const {
    std::size_t total = 0;
    for (const auto& shard : shards_) {
        total += shard->pooled_count();
    }
    return total;
}

}  // namespace kv