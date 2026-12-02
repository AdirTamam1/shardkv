#include "kvstore/store.hpp"

namespace kv {

void Store::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    map_[key] = value;
}

std::optional<std::string> Store::get(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(key);
    if (it == map_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool Store::erase(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.erase(key) > 0;
}

std::size_t Store::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.size();
}

}  // namespace kv