#include "kvstore/pool.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <cstring>

namespace kv {

namespace {

// Read the "next free block" link stored inside a free block.
void* read_next(void* block) {
    void* next = nullptr;
    std::memcpy(&next, block, sizeof(next));
    return next;
}

// Write the link into a free block.
void write_next(void* block, void* next) {
    std::memcpy(block, &next, sizeof(next));
}

}  // namespace

Pool::Pool(std::size_t block_size, std::size_t block_count)
    : block_size_(std::max(block_size, sizeof(void*))),
      block_count_(block_count) {
    if (block_count == 0) {
        throw std::invalid_argument("block_count must be at least 1");
    }

    slab_ = std::make_unique<std::byte[]>(block_size_ * block_count_);

    // Thread the free list through the slab, back to front, so that the first
    // allocation hands out the first block.
    for (std::size_t i = block_count_; i-- > 0;) {
        void* block = slab_.get() + i * block_size_;
        write_next(block, free_list_);
        free_list_ = block;
    }
}

void* Pool::allocate() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (free_list_ == nullptr) {
        return nullptr;
    }
    void* block = free_list_;
    free_list_ = read_next(block);
    ++in_use_;
    return block;
}

void Pool::deallocate(void* p) {
    if (p == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    write_next(p, free_list_);
    free_list_ = p;
    --in_use_;
}

std::size_t Pool::in_use() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return in_use_;
}

}  // namespace kv