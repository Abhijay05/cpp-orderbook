#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "ob/order_book.hpp"
#include "ob/pool.hpp"
#include "test_framework.hpp"

using namespace ob;

TEST(pool_hands_out_distinct_aligned_blocks) {
    FixedBlockPool pool(24, 16, 8);
    CHECK_EQ(pool.block_size(), std::size_t{32});  // rounded up to alignment
    std::set<void*> seen;
    for (int i = 0; i < 8; ++i) {
        void* p = pool.allocate();
        CHECK(reinterpret_cast<std::uintptr_t>(p) % 16 == 0);
        CHECK(seen.insert(p).second);
    }
    CHECK_EQ(pool.in_use(), std::size_t{8});
    CHECK_EQ(pool.chunk_count(), std::size_t{1});
}

TEST(pool_reuses_freed_blocks_lifo) {
    FixedBlockPool pool(64, 64, 4);
    void* a = pool.allocate();
    void* b = pool.allocate();
    pool.deallocate(a);
    CHECK_EQ(pool.allocate(), a);  // most recently freed block is reused (cache-warm)
    pool.deallocate(b);
    CHECK_EQ(pool.in_use(), std::size_t{1});
}

TEST(pool_grows_by_chunks_when_exhausted) {
    FixedBlockPool pool(16, 16, 4, 1);
    std::vector<void*> blocks;
    for (int i = 0; i < 10; ++i) blocks.push_back(pool.allocate());
    CHECK_EQ(pool.chunk_count(), std::size_t{3});
    CHECK_EQ(pool.capacity(), std::size_t{12});
    for (void* p : blocks) pool.deallocate(p);
    CHECK_EQ(pool.in_use(), std::size_t{0});
}

TEST(object_pool_constructs_and_destroys) {
    struct Probe {
        int value;
        explicit Probe(int v) : value(v) {}
    };
    ObjectPool<Probe> pool(2);
    Probe* a = pool.create(7);
    Probe* b = pool.create(9);
    CHECK_EQ(a->value, 7);
    CHECK_EQ(b->value, 9);
    pool.destroy(a);
    pool.destroy(b);
    CHECK_EQ(pool.raw().in_use(), std::size_t{0});
}

TEST(object_pool_orders_are_cache_line_aligned) {
    ObjectPool<Order, 64> pool(16);
    for (int i = 0; i < 16; ++i) {
        Order* o = pool.create();
        CHECK(reinterpret_cast<std::uintptr_t>(o) % 64 == 0);
    }
    CHECK_EQ(pool.raw().block_size(), std::size_t{64});
}

TEST(pool_allocator_backs_std_map_nodes) {
    FixedBlockPool pool(64, 16, 128);
    using Alloc = PoolAllocator<std::pair<const int, int>>;
    {
        std::map<int, int, std::less<int>, Alloc> m{Alloc(&pool)};
        for (int i = 0; i < 1000; ++i) m.emplace(i, i * 2);
        CHECK_EQ(pool.in_use(), std::size_t{1000});
        for (int i = 0; i < 1000; i += 2) m.erase(i);
        CHECK_EQ(pool.in_use(), std::size_t{500});
        CHECK_EQ(m.at(501), 1002);
    }
    CHECK_EQ(pool.in_use(), std::size_t{0});
}

TEST(pool_allocator_falls_back_to_heap_for_arrays) {
    FixedBlockPool pool(16, 16, 4);
    PoolAllocator<int> alloc(&pool);
    int* arr = alloc.allocate(100);  // too big for a block
    arr[99] = 1;
    CHECK_EQ(pool.in_use(), std::size_t{0});
    alloc.deallocate(arr, 100);
}

#ifndef OB_BASELINE
TEST(order_book_price_levels_come_from_the_pool) {
    OrderBook book;
    Order o;
    o.remaining = o.quantity = 1;
    for (int i = 1; i <= 3; ++i) {
        o.id = static_cast<OrderId>(i);
        o.price = 100 + i;
        o.side = Side::Sell;
        book.insert(o);
    }
    o.id = 4;
    o.price = 50;
    o.side = Side::Buy;
    book.insert(o);
    CHECK_EQ(book.pooled_level_nodes(), std::size_t{4});
    book.remove(book.find(2));
    CHECK_EQ(book.pooled_level_nodes(), std::size_t{3});
}
#endif
