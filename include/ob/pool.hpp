#pragma once

#include <cstddef>
#include <new>
#include <utility>
#include <vector>

namespace ob {

// A fixed-block memory pool.
//
// Memory is carved out of large chunks that are allocated (and touched, so the
// pages are faulted in) up front. Free blocks form an intrusive singly linked
// free list, so allocate/deallocate are a couple of pointer moves with no
// locking, no size classes and no system calls on the hot path.
//
// When the pool runs dry it grows by one more chunk rather than failing. That
// costs one latency spike, but rejecting orders because of an internal sizing
// decision would be worse; size `initial_chunks` so growth never happens in
// steady state. Memory is returned to the OS only when the pool is destroyed.
class FixedBlockPool {
public:
    FixedBlockPool(std::size_t block_size, std::size_t alignment, std::size_t blocks_per_chunk,
                   std::size_t initial_chunks = 1);
    ~FixedBlockPool();

    FixedBlockPool(const FixedBlockPool&) = delete;
    FixedBlockPool& operator=(const FixedBlockPool&) = delete;

    void* allocate() {
        if (free_list_ == nullptr) [[unlikely]] {
            grow();
        }
        FreeNode* node = free_list_;
        free_list_ = node->next;
        ++in_use_;
        return node;
    }

    void deallocate(void* p) noexcept {
        free_list_ = ::new (p) FreeNode{free_list_};
        --in_use_;
    }

    std::size_t block_size() const noexcept { return block_size_; }
    std::size_t alignment() const noexcept { return alignment_; }
    std::size_t capacity() const noexcept { return capacity_; }
    std::size_t in_use() const noexcept { return in_use_; }
    std::size_t chunk_count() const noexcept { return chunks_.size(); }

private:
    struct FreeNode {
        FreeNode* next;
    };

    void grow();

    std::size_t block_size_;
    std::size_t alignment_;
    std::size_t chunk_alignment_;
    std::size_t blocks_per_chunk_;
    FreeNode* free_list_ = nullptr;
    std::vector<std::byte*> chunks_;
    std::size_t capacity_ = 0;
    std::size_t in_use_ = 0;
};

// Typed wrapper: constructs / destroys T objects inside pool blocks.
template <class T, std::size_t Align = alignof(T)>
class ObjectPool {
public:
    explicit ObjectPool(std::size_t blocks_per_chunk, std::size_t initial_chunks = 1)
        : pool_(sizeof(T), Align, blocks_per_chunk, initial_chunks) {}

    template <class... Args>
    T* create(Args&&... args) {
        void* p = pool_.allocate();
        try {
            return ::new (p) T(std::forward<Args>(args)...);
        } catch (...) {
            pool_.deallocate(p);
            throw;
        }
    }

    void destroy(T* p) noexcept {
        p->~T();
        pool_.deallocate(p);
    }

    const FixedBlockPool& raw() const noexcept { return pool_; }

private:
    FixedBlockPool pool_;
};

// Standard-library allocator backed by a FixedBlockPool.
//
// Node-based containers (std::map) only ever allocate one node at a time, so
// every single-object allocation that fits in a block is served from the pool.
// Anything else (n > 1, oversized or over-aligned types) falls back to the
// global heap so the allocator is always correct, just not always pooled.
template <class T>
class PoolAllocator {
public:
    using value_type = T;

    explicit PoolAllocator(FixedBlockPool* pool) noexcept : pool_(pool) {}
    template <class U>
    PoolAllocator(const PoolAllocator<U>& other) noexcept : pool_(other.pool()) {}

    T* allocate(std::size_t n) {
        if (pooled(n)) {
            return static_cast<T*>(pool_->allocate());
        }
        return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
    }

    void deallocate(T* p, std::size_t n) noexcept {
        if (pooled(n)) {
            pool_->deallocate(p);
        } else {
            ::operator delete(p, std::align_val_t{alignof(T)});
        }
    }

    FixedBlockPool* pool() const noexcept { return pool_; }

    template <class U>
    bool operator==(const PoolAllocator<U>& other) const noexcept {
        return pool_ == other.pool();
    }

private:
    bool pooled(std::size_t n) const noexcept {
        return n == 1 && sizeof(T) <= pool_->block_size() && alignof(T) <= pool_->alignment();
    }

    FixedBlockPool* pool_;
};

}  // namespace ob
