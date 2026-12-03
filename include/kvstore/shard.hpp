#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace kv {

// One map, one lock. A Shard does not know it is a shard - it has no idea
// how many others exist or how keys are routed to it. That belongs to Store.
class Shard {
public:
    Shard() = default;

    Shard(const Shard&) = delete;
    Shard& operator=(const Shard&) = delete;

    void put(const std::string& key, const std::string& value);

    // Returns a copy, made under the lock, so nothing escapes the mutex.
    std::optional<std::string> get(const std::string& key) const;

    bool erase(const std::string& key);

    std::size_t size() const;

private:
    mutable std::mutex mutex_;

    // guarded by mutex_
    std::unordered_map<std::string, std::string> map_;
};

}  // namespace kv