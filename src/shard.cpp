#include "kvstore/shard.hpp"

namespace kv {

void Shard::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    map_[key] = value;
}

std::optional<std::string> Shard::get(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(key);
    if (it == map_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool Shard::erase(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.erase(key) > 0;
}

std::size_t Shard::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.size();
}

}  // namespace kv