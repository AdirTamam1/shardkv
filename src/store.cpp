#include "kvstore/store.hpp"

#include <functional>
#include <stdexcept>

namespace kv {

Store::Store(std::size_t shard_count) {
    if (shard_count == 0) {
        throw std::invalid_argument("shard_count must be at least 1");
    }
    shards_.reserve(shard_count);
    for (std::size_t i = 0; i < shard_count; ++i) {
        shards_.push_back(std::make_unique<Shard>());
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

}  // namespace kv