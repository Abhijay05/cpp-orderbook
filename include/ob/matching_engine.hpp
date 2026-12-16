#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ob/account.hpp"
#include "ob/events.hpp"
#include "ob/order_book.hpp"

namespace ob {

// Single-instrument matching engine with account balances.
//
// Every request runs to completion on the calling thread: validate -> reserve
// funds -> match against the opposite side (price-time priority) -> settle each
// fill -> rest, or cancel the remainder. The engine is deliberately
// single-threaded and deterministic: the same request sequence always yields
// the same events and ids, which is what makes it replayable and testable.
//
// Order lifecycle (events in order):
//   submit -> Rejected                                    (validation / funds)
//   submit -> Accepted -> Trade* -> Filled                (fully filled)
//   submit -> Accepted -> Trade* -> (rests in book)       (GTC limit remainder)
//   submit -> Accepted -> Trade* -> Canceled(Unfilled)    (IOC / market remainder)
//   resting -> Trade* -> Filled | Canceled(UserRequested | SelfTradePrevention)
//
// Balances: a buy limit reserves price * qty quote, a sell reserves qty base.
// Fills move reserved funds to the counterparty; a buy that fills at a better
// price than its limit gets the difference back immediately. A market buy has
// no price to reserve against, so it is checked against available quote at
// each fill and stops (Canceled(InsufficientFunds)) when it cannot afford more.
class MatchingEngine {
public:
    explicit MatchingEngine(EventListener* listener = nullptr, BookConfig cfg = {});

    void set_listener(EventListener* listener) noexcept;

    // --- accounts -------------------------------------------------------
    AccountId create_account();
    bool deposit(AccountId account, Asset asset, Amount amount);
    bool withdraw(AccountId account, Asset asset, Amount amount);  // available funds only
    const Account* account(AccountId id) const noexcept {
        return id < accounts_.size() ? &accounts_[id] : nullptr;
    }
    std::size_t account_count() const noexcept { return accounts_.size(); }
    Amount total_supply(Asset asset) const noexcept { return supply_[index(asset)]; }

    // --- orders ---------------------------------------------------------
    // Return the new order id, or kNoOrderId if rejected.
    OrderId submit_limit(AccountId account, Side side, Price price, Qty qty,
                         TimeInForce tif = TimeInForce::GTC);
    OrderId submit_market(AccountId account, Side side, Qty qty);
    bool cancel(AccountId account, OrderId order_id);

    // --- inspection -----------------------------------------------------
    const OrderBook& book() const noexcept { return book_; }

    // Book invariants plus: reserved balances equal what resting orders hold,
    // nothing is negative, and every asset's total supply is conserved.
    std::optional<std::string> validate() const;

private:
    enum class MatchResult : std::uint8_t { Filled, NoLiquidity, OutOfFunds };

    static constexpr std::size_t index(Asset a) noexcept { return static_cast<std::size_t>(a); }

    OrderId accept_and_execute(Order& taker);
    MatchResult match(Order& taker);
    void settle(const Order& taker, const Order& maker, Qty qty, Price price) noexcept;
    void cancel_resting(Order* order, CancelReason reason) noexcept;
    void release(const Order& order, Qty qty) noexcept;
    OrderId reject(RequestKind kind, OrderId id, AccountId account, RejectReason reason);

    EventListener* listener_;
    OrderBook book_;
    std::vector<Account> accounts_;
    std::array<Amount, 2> supply_{};
    OrderId next_order_id_ = 1;
    std::uint64_t next_trade_id_ = 1;
};

}  // namespace ob
