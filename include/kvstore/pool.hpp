#pragma once

#include <cstddef>
#include <memory>
#include <mutex>

namespace kv {

// A fixed-size block allocator. One large slab is carved into equal blocks at
// construction; allocate() and deallocate() move blocks on and off a free
// list. The list is threaded through the free blocks themselves, so it costs
// no memory of its own.
//
// This is faster than malloc only because it gives up what malloc must
// provide: arbitrary sizes, arbitrary lifetimes, returning memory to the OS.
class Pool {
public:
    // block_size is rounded up to at least the size of a pointer, since a
    // free block must be able to hold the link to the next one.
    Pool(std::size_t block_size, std::size_t block_count);

    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    // Returns nullptr when the pool is exhausted. The caller decides what to
    // do about that - this allocator never grows.
    void* allocate();

    // p must have come from this pool and must not already be free.
    void deallocate(void* p);

    std::size_t block_size() const { return block_size_; }
    std::size_t capacity() const { return block_count_; }

    // Approximate under concurrent use; exact when quiescent.
    std::size_t in_use() const;

private:
    const std::size_t block_size_;
    const std::size_t block_count_;

    std::unique_ptr<std::byte[]> slab_;

    mutable std::mutex mutex_;

    // guarded by mutex_
    void* free_list_ = nullptr;
    // guarded by mutex_
    std::size_t in_use_ = 0;
};

}  // namespace kv