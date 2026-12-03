#include "kvstore/store.hpp"

#include <functional>

namespace kv {

std::size_t Store::index(const std::string& key) const {
    return std::hash<std::string>{}(key) % kShards;
}

std::size_t Store::shard_size(std::size_t i) const {
    return shards_[i].size();
}

void Store::put(const std::string& key, const std::string& value) {
    shards_[index(key)].put(key, value);
}

std::optional<std::string> Store::get(const std::string& key) const {
    return shards_[index(key)].get(key);
}

bool Store::erase(const std::string& key) {
    return shards_[index(key)].erase(key);
}

std::size_t Store::size() const {
    std::size_t total = 0;
    for (const auto& shard : shards_) {
        total += shard.size();
    }
    return total;
}

}  // namespace kv