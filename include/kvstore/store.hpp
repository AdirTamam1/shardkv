#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace kv {

// Step 1: a single map behind a single mutex.
// Correct, and deliberately the slow baseline that step 2 is measured against.
class Store {
public:
    Store() = default;

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void put(const std::string& key, const std::string& value);

    // Returns a copy, made under the lock, so nothing escapes the mutex.
    std::optional<std::string> get(const std::string& key) const;

    // True if a key was removed.
    bool erase(const std::string& key);

    std::size_t size() const;

private:
    mutable std::mutex mutex_;

    // guarded by mutex_
    std::unordered_map<std::string, std::string> map_;
};

}  // namespace kv
