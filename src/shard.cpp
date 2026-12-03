#include "kvstore/shard.hpp"

#include <cstring>

namespace kv {

Shard::Shard(Pool* pool) : pool_(pool) {}

Shard::~Shard() {
    // Every block handed out must come back, including on destruction.
    for (auto& [key, entry] : map_) {
        release(entry);
    }
}

void Shard::release(Entry& entry) {
    if (entry.block != nullptr) {
        pool_->deallocate(entry.block);
        entry.block = nullptr;
        entry.length = 0;
        --pooled_count_;
    }
}

void Shard::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);

    Entry& entry = map_[key];

    // An overwrite must free the old block before taking a new one.
    release(entry);
    entry.fallback.clear();

    if (pool_ != nullptr && value.size() <= pool_->block_size()) {
        if (void* block = pool_->allocate()) {
            std::memcpy(block, value.data(), value.size());
            entry.block = static_cast<char*>(block);
            entry.length = value.size();
            ++pooled_count_;
            return;
        }
        // Pool exhausted - fall through to the string path.
    }

    entry.fallback = value;
}

std::optional<std::string> Shard::get(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = map_.find(key);
    if (it == map_.end()) {
        return std::nullopt;
    }

    const Entry& entry = it->second;
    if (entry.block != nullptr) {
        return std::string(entry.block, entry.length);
    }
    return entry.fallback;
}

bool Shard::erase(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = map_.find(key);
    if (it == map_.end()) {
        return false;
    }
    release(it->second);
    map_.erase(it);
    return true;
}

std::size_t Shard::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.size();
}

std::size_t Shard::pooled_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pooled_count_;
}

}  // namespace kv