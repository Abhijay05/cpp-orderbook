#include "ob/order_book.hpp"

#include <sstream>

namespace ob {

namespace {

// Room for one red-black tree node holding a (price, PriceLevel) pair:
// both libc++ and libstdc++ use three pointers plus a colour flag as header.
constexpr std::size_t kLevelNodeBlock =
    sizeof(std::pair<const Price, PriceLevel>) + 4 * sizeof(void*);

}  // namespace

OrderBook::OrderBook(BookConfig cfg)
    : level_nodes_(kLevelNodeBlock, alignof(std::max_align_t), cfg.level_capacity),
      orders_(cfg.order_capacity, 1),
#ifdef OB_BASELINE
      bids_(),
      asks_(),
#else
      bids_(BidLevels::allocator_type(&level_nodes_)),
      asks_(AskLevels::allocator_type(&level_nodes_)),
#endif
      index_(cfg.order_capacity) {
}

OrderBook::~OrderBook() {
    // Destroy orders through the store so the baseline heap build does not leak.
    std::vector<Order*> all;
    all.reserve(order_count());
    for (auto& [px, level] : bids_) {
        for (Order* o = level.head; o != nullptr; o = o->next) all.push_back(o);
    }
    for (auto& [px, level] : asks_) {
        for (Order* o = level.head; o != nullptr; o = o->next) all.push_back(o);
    }
    bids_.clear();
    asks_.clear();
    for (Order* o : all) orders_.destroy(o);
}

Order* OrderBook::insert(const Order& src) {
    Order* o = orders_.create(src);
    PriceLevel* level;
    if (src.side == Side::Buy) {
        level = &bids_.try_emplace(src.price).first->second;
    } else {
        level = &asks_.try_emplace(src.price).first->second;
    }
    level->price = src.price;
    level->push_back(o);
    index_.insert(o->id, o);
    return o;
}

template <class Levels>
void OrderBook::erase_level(Levels& levels, PriceLevel* level) noexcept {
    // Fills always empty the best level, which is begin(): erase it by
    // iterator (amortized O(1)) and only pay the O(log L) search otherwise.
    auto first = levels.begin();
    if (&first->second == level) {
        levels.erase(first);
    } else {
        levels.erase(level->price);
    }
}

void OrderBook::remove(Order* o) noexcept {
    PriceLevel* level = o->level;
    level->unlink(o);
    if (level->empty()) {
        if (o->side == Side::Buy) {
            erase_level(bids_, level);
        } else {
            erase_level(asks_, level);
        }
    }
    index_.erase(o->id);
    orders_.destroy(o);
}

std::optional<Price> OrderBook::best_price(Side side) const noexcept {
    if (side == Side::Buy) {
        if (bids_.empty()) return std::nullopt;
        return bids_.begin()->first;
    }
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::vector<LevelView> OrderBook::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelView> out;
    auto collect = [&](const auto& levels) {
        for (const auto& [px, level] : levels) {
            if (out.size() >= max_levels) break;
            out.push_back(LevelView{px, level.total_qty, level.count});
        }
    };
    if (side == Side::Buy) {
        collect(bids_);
    } else {
        collect(asks_);
    }
    return out;
}

template <class Levels>
std::optional<std::string> OrderBook::validate_side(const Levels& levels, Side side,
                                                    std::size_t& orders_seen) const {
    auto fail = [&](Price px, const std::string& what) {
        std::ostringstream os;
        os << to_string(side) << " level " << px << ": " << what;
        return std::optional<std::string>(os.str());
    };
    for (const auto& [px, level] : levels) {
        if (level.price != px) return fail(px, "level.price does not match key");
        if (level.empty()) return fail(px, "empty level left in tree");
        Qty sum = 0;
        std::uint32_t n = 0;
        const Order* prev = nullptr;
        for (const Order* o = level.head; o != nullptr; o = o->next) {
            if (o->prev != prev) return fail(px, "broken prev link");
            if (o->level != &level) return fail(px, "order points at wrong level");
            if (o->price != px) return fail(px, "order price differs from level");
            if (o->side != side) return fail(px, "order on wrong side");
            if (o->remaining <= 0 || o->remaining > o->quantity) {
                return fail(px, "order remaining out of range");
            }
            if (prev != nullptr && prev->id >= o->id) return fail(px, "FIFO (time priority) violated");
            if (index_.find(o->id) != o) return fail(px, "order missing from id index");
            sum += o->remaining;
            ++n;
            prev = o;
        }
        if (level.tail != prev) return fail(px, "tail pointer wrong");
        if (sum != level.total_qty) return fail(px, "total_qty out of sync");
        if (n != level.count) return fail(px, "count out of sync");
        orders_seen += n;
    }
    return std::nullopt;
}

std::optional<std::string> OrderBook::validate() const {
    std::size_t orders_seen = 0;
    if (auto e = validate_side(bids_, Side::Buy, orders_seen)) return e;
    if (auto e = validate_side(asks_, Side::Sell, orders_seen)) return e;
    if (orders_seen != index_.size()) return std::string("id index size differs from book");
    auto bid = best_price(Side::Buy);
    auto ask = best_price(Side::Sell);
    if (bid && ask && *bid >= *ask) return std::string("book is crossed");
    return std::nullopt;
}

}  // namespace ob
