#include "ob/pool.hpp"

#include <algorithm>

namespace ob {

namespace {

constexpr std::size_t round_up(std::size_t n, std::size_t multiple) {
    return (n + multiple - 1) / multiple * multiple;
}

constexpr std::size_t kCacheLine = 64;

}  // namespace

FixedBlockPool::FixedBlockPool(std::size_t block_size, std::size_t alignment,
                               std::size_t blocks_per_chunk, std::size_t initial_chunks)
    : alignment_(std::max(alignment, alignof(FreeNode))),
      blocks_per_chunk_(std::max<std::size_t>(blocks_per_chunk, 1)) {
    block_size_ = round_up(std::max(block_size, sizeof(FreeNode)), alignment_);
    chunk_alignment_ = std::max(alignment_, kCacheLine);
    for (std::size_t i = 0; i < initial_chunks; ++i) {
        grow();
    }
}

FixedBlockPool::~FixedBlockPool() {
    for (std::byte* chunk : chunks_) {
        ::operator delete(chunk, std::align_val_t{chunk_alignment_});
    }
}

void FixedBlockPool::grow() {
    auto* chunk = static_cast<std::byte*>(
        ::operator new(block_size_ * blocks_per_chunk_, std::align_val_t{chunk_alignment_}));
    chunks_.push_back(chunk);

    // Thread blocks onto the free list back to front so that allocation hands
    // out ascending addresses (better locality for orders created together).
    // Writing every link also pre-faults every page of the chunk now instead
    // of on the matching path.
    for (std::size_t i = blocks_per_chunk_; i-- > 0;) {
        free_list_ = ::new (chunk + i * block_size_) FreeNode{free_list_};
    }
    capacity_ += blocks_per_chunk_;
}

}  // namespace ob
