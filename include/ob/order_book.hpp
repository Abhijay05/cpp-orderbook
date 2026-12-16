#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ob/id_map.hpp"
#include "ob/order.hpp"
#include "ob/pool.hpp"

#ifdef OB_BASELINE
#include <unordered_map>
#endif

namespace ob {

struct BookConfig {
    // Pre-sizing. Growth past these is allowed but costs a latency spike.
    std::size_t order_capacity = 1 << 16;  // resting orders
    std::size_t level_capacity = 1 << 12;  // distinct price levels per book
};

struct LevelView {
    Price price;
    Qty quantity;
    std::uint32_t orders;
};

namespace detail {

#ifdef OB_BASELINE
// Baseline build (-DOB_BASELINE): plain standard-library containers and the
// global heap, used by the benchmark to measure what the custom pieces buy.
class OrderStore {
public:
    OrderStore(std::size_t, std::size_t) {}
    Order* create(const Order& o) { return new Order(o); }
    void destroy(Order* o) noexcept { delete o; }
};

class OrderIndex {
public:
    explicit OrderIndex(std::size_t) {}
    bool insert(OrderId id, Order* o) { return map_.emplace(id, o).second; }
    Order* find(OrderId id) const noexcept {
        auto it = map_.find(id);
        return it == map_.end() ? nullptr : it->second;
    }
    bool erase(OrderId id) noexcept { return map_.erase(id) != 0; }
    std::size_t size() const noexcept { return map_.size(); }

private:
    std::unordered_map<OrderId, Order*> map_;
};

template <class T>
using LevelAlloc = std::allocator<T>;
#else
using OrderStore = ObjectPool<Order, 64>;  // one cache line per order
using OrderIndex = IdMap<Order*>;
template <class T>
using LevelAlloc = PoolAllocator<T>;
#endif

}  // namespace detail

// The order book: data structures only. It knows how to keep orders sorted by
// price-time priority and how to find them; the rules (validation, matching,
// balances) live in MatchingEngine.
//
//  bids_/asks_ : red-black trees (std::map) keyed by price, best price first
//                (std::greater for bids, std::less for asks), so the best level
//                is always begin() in O(1) and inserting a new level is
//                O(log L) for L levels. Tree nodes come from a pool.
//  PriceLevel  : intrusive FIFO queue of orders at that price.
//  index_      : order id -> Order* for O(1) average cancel / lookup.
//  orders_     : pool that owns every resting Order.
class OrderBook {
public:
    explicit OrderBook(BookConfig cfg = {});
    ~OrderBook();

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // Copies `o` into the book at the back of its price level.
    Order* insert(const Order& o);
    // Unlinks and frees a resting order (erasing its level if now empty).
    void remove(Order* o) noexcept;
    // Partial fill of a resting order: keeps level totals in sync.
    void reduce(Order* o, Qty qty) noexcept {
        o->remaining -= qty;
        o->level->total_qty -= qty;
    }

    Order* find(OrderId id) const noexcept { return index_.find(id); }

    // Oldest order at the best price on `side`, or nullptr if that side is empty.
    Order* best_order(Side side) noexcept {
        if (side == Side::Buy) {
            return bids_.empty() ? nullptr : bids_.begin()->second.head;
        }
        return asks_.empty() ? nullptr : asks_.begin()->second.head;
    }

    std::optional<Price> best_price(Side side) const noexcept;
    std::vector<LevelView> depth(Side side, std::size_t max_levels) const;

    std::size_t order_count() const noexcept { return index_.size(); }
    std::size_t level_count(Side side) const noexcept {
        return side == Side::Buy ? bids_.size() : asks_.size();
    }
    // Number of tree nodes currently served by the level pool (0 in baseline).
    std::size_t pooled_level_nodes() const noexcept { return level_nodes_.in_use(); }

    // Visits every resting order, both sides, in priority order.
    template <class F>
    void for_each_order(F&& f) const {
        for (const auto& [px, level] : bids_) {
            for (const Order* o = level.head; o != nullptr; o = o->next) f(*o);
        }
        for (const auto& [px, level] : asks_) {
            for (const Order* o = level.head; o != nullptr; o = o->next) f(*o);
        }
    }

    // Full structural check (O(n)); returns a description of the first broken
    // invariant, or nullopt. Used by tests and the stress harness.
    std::optional<std::string> validate() const;

private:
    using LevelNode = std::pair<const Price, PriceLevel>;
    using BidLevels =
        std::map<Price, PriceLevel, std::greater<Price>, detail::LevelAlloc<LevelNode>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<Price>, detail::LevelAlloc<LevelNode>>;

    template <class Levels>
    static void erase_level(Levels& levels, PriceLevel* level) noexcept;
    template <class Levels>
    std::optional<std::string> validate_side(const Levels& levels, Side side,
                                             std::size_t& orders_seen) const;

    // Declaration order matters: pools must outlive the containers using them.
    FixedBlockPool level_nodes_;
    detail::OrderStore orders_;
    BidLevels bids_;
    AskLevels asks_;
    detail::OrderIndex index_;
};

}  // namespace ob
