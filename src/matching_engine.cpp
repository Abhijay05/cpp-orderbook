#include "ob/matching_engine.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

namespace ob {

namespace {

EventListener g_null_listener;  // no-op sink so the hot path never null-checks

}  // namespace

MatchingEngine::MatchingEngine(EventListener* listener, BookConfig cfg)
    : listener_(listener != nullptr ? listener : &g_null_listener), book_(cfg) {}

void MatchingEngine::set_listener(EventListener* listener) noexcept {
    listener_ = listener != nullptr ? listener : &g_null_listener;
}

// ---------------------------------------------------------------------------
// Accounts
// ---------------------------------------------------------------------------

AccountId MatchingEngine::create_account() {
    accounts_.emplace_back();
    return static_cast<AccountId>(accounts_.size() - 1);
}

bool MatchingEngine::deposit(AccountId id, Asset asset, Amount amount) {
    if (id >= accounts_.size() || amount <= 0) return false;
    // Capping total supply at INT64_MAX guarantees that no single balance (or
    // sum of balances) can ever overflow, however trades move funds around.
    Amount& supply = supply_[index(asset)];
    if (amount > std::numeric_limits<Amount>::max() - supply) return false;
    supply += amount;
    accounts_[id].of(asset).available += amount;
    return true;
}

bool MatchingEngine::withdraw(AccountId id, Asset asset, Amount amount) {
    if (id >= accounts_.size() || amount <= 0) return false;
    Balance& b = accounts_[id].of(asset);
    if (b.available < amount) return false;
    b.available -= amount;
    supply_[index(asset)] -= amount;
    return true;
}

// ---------------------------------------------------------------------------
// Order entry
// ---------------------------------------------------------------------------

OrderId MatchingEngine::reject(RequestKind kind, OrderId id, AccountId account,
                               RejectReason reason) {
    listener_->on_rejected(OrderRejected{kind, id, account, reason});
    return kNoOrderId;
}

OrderId MatchingEngine::submit_limit(AccountId account, Side side, Price price, Qty qty,
                                     TimeInForce tif) {
    if (account >= accounts_.size()) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::UnknownAccount);
    }
    if (price <= 0 || price > kMaxPrice) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::InvalidPrice);
    }
    if (qty <= 0 || qty > kMaxQty) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::InvalidQuantity);
    }

    // Reserve the worst case up front: a buy can never pay more than its
    // limit, a sell can never deliver more than its quantity.
    Balance& funds = side == Side::Buy ? accounts_[account].quote : accounts_[account].base;
    const Amount needed = side == Side::Buy ? price * qty : qty;
    if (funds.available < needed) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::InsufficientFunds);
    }
    funds.available -= needed;
    funds.reserved += needed;

    Order taker;
    taker.price = price;
    taker.quantity = qty;
    taker.remaining = qty;
    taker.account = account;
    taker.side = side;
    taker.type = OrderType::Limit;
    taker.tif = tif;
    return accept_and_execute(taker);
}

OrderId MatchingEngine::submit_market(AccountId account, Side side, Qty qty) {
    if (account >= accounts_.size()) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::UnknownAccount);
    }
    if (qty <= 0 || qty > kMaxQty) {
        return reject(RequestKind::NewOrder, kNoOrderId, account, RejectReason::InvalidQuantity);
    }
    if (side == Side::Sell) {
        // The base quantity is known, so a market sell reserves like a limit sell.
        Balance& base = accounts_[account].base;
        if (base.available < qty) {
            return reject(RequestKind::NewOrder, kNoOrderId, account,
                          RejectReason::InsufficientFunds);
        }
        base.available -= qty;
        base.reserved += qty;
    }
    // A market buy reserves nothing: its cost is unknown until it fills, so
    // match() checks affordability fill by fill. This is safe because the
    // whole order executes atomically on this thread.

    Order taker;
    taker.quantity = qty;
    taker.remaining = qty;
    taker.account = account;
    taker.side = side;
    taker.type = OrderType::Market;
    taker.tif = TimeInForce::IOC;
    return accept_and_execute(taker);
}

OrderId MatchingEngine::accept_and_execute(Order& taker) {
    taker.id = next_order_id_++;
    listener_->on_accepted(OrderAccepted{taker.id, taker.account, taker.side, taker.type,
                                         taker.tif, taker.price, taker.quantity});

    const MatchResult result = match(taker);

    if (taker.remaining == 0) {
        listener_->on_filled(OrderFilled{taker.id, taker.account});
    } else if (taker.type == OrderType::Limit && taker.tif == TimeInForce::GTC) {
        book_.insert(taker);  // rests; its reservation stays locked
    } else {
        release(taker, taker.remaining);
        listener_->on_canceled(OrderCanceled{taker.id, taker.account, taker.remaining,
                                             result == MatchResult::OutOfFunds
                                                 ? CancelReason::InsufficientFunds
                                                 : CancelReason::Unfilled});
    }
    return taker.id;
}

bool MatchingEngine::cancel(AccountId account, OrderId order_id) {
    if (account >= accounts_.size()) {
        reject(RequestKind::Cancel, order_id, account, RejectReason::UnknownAccount);
        return false;
    }
    Order* order = book_.find(order_id);
    if (order == nullptr) {
        reject(RequestKind::Cancel, order_id, account, RejectReason::UnknownOrder);
        return false;
    }
    if (order->account != account) {
        reject(RequestKind::Cancel, order_id, account, RejectReason::NotOrderOwner);
        return false;
    }
    cancel_resting(order, CancelReason::UserRequested);
    return true;
}

// ---------------------------------------------------------------------------
// Matching and settlement
// ---------------------------------------------------------------------------

MatchingEngine::MatchResult MatchingEngine::match(Order& taker) {
    const Side maker_side = opposite(taker.side);
    while (taker.remaining > 0) {
        Order* maker = book_.best_order(maker_side);
        if (maker == nullptr) return MatchResult::NoLiquidity;

        const Price price = maker->price;  // trades print at the resting price
        if (taker.type == OrderType::Limit &&
            (taker.side == Side::Buy ? price > taker.price : price < taker.price)) {
            return MatchResult::NoLiquidity;  // best price no longer crosses
        }

        if (maker->account == taker.account) {
            // Self-trade prevention, "cancel resting" policy: an account never
            // trades with itself; its stale resting order is removed and the
            // taker keeps sweeping.
            cancel_resting(maker, CancelReason::SelfTradePrevention);
            continue;
        }

        Qty qty = std::min(taker.remaining, maker->remaining);
        if (taker.type == OrderType::Market && taker.side == Side::Buy) {
            const Qty affordable = accounts_[taker.account].quote.available / price;
            if (affordable == 0) return MatchResult::OutOfFunds;
            qty = std::min(qty, affordable);
        }

        settle(taker, *maker, qty, price);
        taker.remaining -= qty;
        book_.reduce(maker, qty);

        const bool taker_buys = taker.side == Side::Buy;
        listener_->on_trade(Trade{next_trade_id_++, taker.id, maker->id,
                                  taker_buys ? taker.account : maker->account,
                                  taker_buys ? maker->account : taker.account, taker.side, price,
                                  qty, taker.remaining, maker->remaining});

        if (maker->remaining == 0) {
            listener_->on_filled(OrderFilled{maker->id, maker->account});
            book_.remove(maker);
        }
    }
    return MatchResult::Filled;
}

void MatchingEngine::settle(const Order& taker, const Order& maker, Qty qty,
                            Price price) noexcept {
    const Amount notional = price * qty;
    const bool taker_buys = taker.side == Side::Buy;
    const Order& buy = taker_buys ? taker : maker;
    const Order& sell = taker_buys ? maker : taker;
    Account& buyer = accounts_[buy.account];
    Account& seller = accounts_[sell.account];

    // Buyer pays quote, receives base.
    if (buy.type == OrderType::Market) {
        buyer.quote.available -= notional;  // checked affordable in match()
    } else {
        // Reserved at the buy's own limit; any price improvement is refunded.
        buyer.quote.reserved -= buy.price * qty;
        buyer.quote.available += (buy.price - price) * qty;
    }
    buyer.base.available += qty;

    // Seller delivers reserved base, receives quote.
    seller.base.reserved -= qty;
    seller.quote.available += notional;
}

void MatchingEngine::release(const Order& order, Qty qty) noexcept {
    Account& a = accounts_[order.account];
    if (order.side == Side::Sell) {
        a.base.reserved -= qty;
        a.base.available += qty;
    } else if (order.type == OrderType::Limit) {
        const Amount amount = order.price * qty;
        a.quote.reserved -= amount;
        a.quote.available += amount;
    }
    // market buy: nothing was reserved
}

void MatchingEngine::cancel_resting(Order* order, CancelReason reason) noexcept {
    release(*order, order->remaining);
    listener_->on_canceled(OrderCanceled{order->id, order->account, order->remaining, reason});
    book_.remove(order);
}

// ---------------------------------------------------------------------------
// Invariants
// ---------------------------------------------------------------------------

std::optional<std::string> MatchingEngine::validate() const {
    if (auto e = book_.validate()) return e;

    std::vector<Amount> quote_held(accounts_.size(), 0);
    std::vector<Amount> base_held(accounts_.size(), 0);
    bool bad_owner = false;
    book_.for_each_order([&](const Order& o) {
        if (o.account >= accounts_.size()) {
            bad_owner = true;
            return;
        }
        if (o.side == Side::Buy) {
            quote_held[o.account] += o.price * o.remaining;
        } else {
            base_held[o.account] += o.remaining;
        }
    });
    if (bad_owner) return std::string("resting order owned by unknown account");

    Amount base_total = 0;
    Amount quote_total = 0;
    for (std::size_t i = 0; i < accounts_.size(); ++i) {
        const Account& a = accounts_[i];
        auto fail = [&](const char* what) {
            std::ostringstream os;
            os << "account " << i << ": " << what;
            return std::optional<std::string>(os.str());
        };
        if (a.base.available < 0 || a.base.reserved < 0) return fail("negative base balance");
        if (a.quote.available < 0 || a.quote.reserved < 0) return fail("negative quote balance");
        if (a.quote.reserved != quote_held[i]) return fail("quote reserved != resting buys");
        if (a.base.reserved != base_held[i]) return fail("base reserved != resting sells");
        base_total += a.base.total();
        quote_total += a.quote.total();
    }
    if (base_total != supply_[index(Asset::Base)]) return std::string("base supply not conserved");
    if (quote_total != supply_[index(Asset::Quote)]) {
        return std::string("quote supply not conserved");
    }
    return std::nullopt;
}

}  // namespace ob
