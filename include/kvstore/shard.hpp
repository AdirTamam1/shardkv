#pragma once

#include "kvstore/pool.hpp"

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace kv {

// One map, one lock. A Shard does not know it is a shard - it has no idea how
// many others exist or how keys are routed to it. That belongs to Store.
//
// Values live in pool blocks when a pool is supplied and the value fits;
// otherwise in a plain std::string. Both paths stay in the tree so the pool
// can be measured against new/delete.
class Shard {
public:
    // pool == nullptr means every value takes the std::string path. That is
    // the baseline the pool is measured against.
    explicit Shard(Pool* pool = nullptr);
    ~Shard();

    Shard(const Shard&) = delete;
    Shard& operator=(const Shard&) = delete;

    void put(const std::string& key, const std::string& value);
    std::optional<std::string> get(const std::string& key) const;
    bool erase(const std::string& key);
    std::size_t size() const;

    // How many values took the pool path. For benchmarks: a pool that is
    // never hit explains a benchmark that shows no difference.
    std::size_t pooled_count() const;

private:
    // A value is either in a pool block or in a std::string, never both.
    struct Entry {
        char* block = nullptr;      // owned by pool_, null if not pooled
        std::size_t length = 0;     // bytes used in block
        std::string fallback;       // used when block == nullptr
    };

    // Releases an entry's block back to the pool. Caller holds mutex_.
    void release(Entry& entry);

    Pool* const pool_;  // not owned; null means no pooling

    mutable std::mutex mutex_;

    // guarded by mutex_
    std::unordered_map<std::string, Entry> map_;
    // guarded by mutex_
    std::size_t pooled_count_ = 0;
};

}  // namespace kv