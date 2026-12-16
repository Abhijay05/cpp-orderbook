#pragma once

// A deliberately naive reference implementation of the same exchange rules,
// used only for differential testing. Resting orders live in one flat vector;
// finding the best maker is a linear scan for (best price, lowest id). It is
// O(n) per step and allocates freely, but it is short enough to be obviously
// correct, so any divergence from MatchingEngine points at a data-structure bug
// (tree / intrusive list / hash map / pool) in the optimized engine.

#include <algorithm>
#include <limits>
#include <vector>

#include "ob/account.hpp"
#include "ob/events.hpp"

namespace testing {

class ReferenceEngine {
public:
    explicit ReferenceEngine(ob::EventListener* listener) : l_(listener) {}

    ob::AccountId create_account() {
        accounts_.emplace_back();
        return static_cast<ob::AccountId>(accounts_.size() - 1);
    }

    bool deposit(ob::AccountId id, ob::Asset asset, ob::Amount amount) {
        if (id >= accounts_.size() || amount <= 0) return false;
        accounts_[id].of(asset).available += amount;
        return true;
    }

    const ob::Account* account(ob::AccountId id) const {
        return id < accounts_.size() ? &accounts_[id] : nullptr;
    }

    ob::OrderId submit_limit(ob::AccountId acct, ob::Side side, ob::Price price, ob::Qty qty,
                             ob::TimeInForce tif = ob::TimeInForce::GTC) {
        using namespace ob;
        if (acct >= accounts_.size()) return reject(RejectReason::UnknownAccount, acct);
        if (price <= 0 || price > kMaxPrice) return reject(RejectReason::InvalidPrice, acct);
        if (qty <= 0 || qty > kMaxQty) return reject(RejectReason::InvalidQuantity, acct);
        Balance& b = side == Side::Buy ? accounts_[acct].quote : accounts_[acct].base;
        const Amount need = side == Side::Buy ? price * qty : qty;
        if (b.available < need) return reject(RejectReason::InsufficientFunds, acct);
        b.available -= need;
        b.reserved += need;
        return run(R{0, acct, side, OrderType::Limit, tif, price, qty, qty});
    }

    ob::OrderId submit_market(ob::AccountId acct, ob::Side side, ob::Qty qty) {
        using namespace ob;
        if (acct >= accounts_.size()) return reject(RejectReason::UnknownAccount, acct);
        if (qty <= 0 || qty > kMaxQty) return reject(RejectReason::InvalidQuantity, acct);
        if (side == Side::Sell) {
            Balance& b = accounts_[acct].base;
            if (b.available < qty) return reject(RejectReason::InsufficientFunds, acct);
            b.available -= qty;
            b.reserved += qty;
        }
        return run(R{0, acct, side, OrderType::Market, TimeInForce::IOC, 0, qty, qty});
    }

    bool cancel(ob::AccountId acct, ob::OrderId id) {
        using namespace ob;
        auto fail = [&](RejectReason r) {
            l_->on_rejected(OrderRejected{RequestKind::Cancel, id, acct, r});
            return false;
        };
        if (acct >= accounts_.size()) return fail(RejectReason::UnknownAccount);
        auto it = std::find_if(book_.begin(), book_.end(), [&](const R& r) { return r.id == id; });
        if (it == book_.end()) return fail(RejectReason::UnknownOrder);
        if (it->acct != acct) return fail(RejectReason::NotOrderOwner);
        cancel_at(static_cast<std::size_t>(it - book_.begin()), CancelReason::UserRequested);
        return true;
    }

    std::size_t resting() const { return book_.size(); }

private:
    struct R {
        ob::OrderId id;
        ob::AccountId acct;
        ob::Side side;
        ob::OrderType type;
        ob::TimeInForce tif;
        ob::Price price;
        ob::Qty qty;
        ob::Qty rem;
    };

    ob::OrderId reject(ob::RejectReason reason, ob::AccountId acct) {
        l_->on_rejected(ob::OrderRejected{ob::RequestKind::NewOrder, ob::kNoOrderId, acct, reason});
        return ob::kNoOrderId;
    }

    // Index of the best resting order on `side`: best price, then lowest id.
    long best(ob::Side side) const {
        long best = -1;
        for (std::size_t i = 0; i < book_.size(); ++i) {
            const R& r = book_[i];
            if (r.side != side) continue;
            if (best < 0) {
                best = static_cast<long>(i);
                continue;
            }
            const R& b = book_[static_cast<std::size_t>(best)];
            const bool better = side == ob::Side::Buy ? r.price > b.price : r.price < b.price;
            if (better || (r.price == b.price && r.id < b.id)) best = static_cast<long>(i);
        }
        return best;
    }

    void release(const R& r, ob::Qty q) {
        ob::Account& a = accounts_[r.acct];
        if (r.side == ob::Side::Sell) {
            a.base.reserved -= q;
            a.base.available += q;
        } else if (r.type == ob::OrderType::Limit) {
            a.quote.reserved -= r.price * q;
            a.quote.available += r.price * q;
        }
    }

    void cancel_at(std::size_t i, ob::CancelReason reason) {
        const R r = book_[i];
        release(r, r.rem);
        l_->on_canceled(ob::OrderCanceled{r.id, r.acct, r.rem, reason});
        book_.erase(book_.begin() + static_cast<long>(i));
    }

    ob::OrderId run(R t) {
        using namespace ob;
        t.id = next_id_++;
        l_->on_accepted(OrderAccepted{t.id, t.acct, t.side, t.type, t.tif, t.price, t.qty});
        bool out_of_funds = false;
        while (t.rem > 0) {
            const long bi = best(opposite(t.side));
            if (bi < 0) break;
            R& m = book_[static_cast<std::size_t>(bi)];
            if (t.type == OrderType::Limit &&
                (t.side == Side::Buy ? m.price > t.price : m.price < t.price)) {
                break;
            }
            if (m.acct == t.acct) {
                cancel_at(static_cast<std::size_t>(bi), CancelReason::SelfTradePrevention);
                continue;
            }
            Qty q = std::min(t.rem, m.rem);
            const Price px = m.price;
            if (t.type == OrderType::Market && t.side == Side::Buy) {
                const Qty afford = accounts_[t.acct].quote.available / px;
                if (afford == 0) {
                    out_of_funds = true;
                    break;
                }
                q = std::min(q, afford);
            }
            const R& buy = t.side == Side::Buy ? t : m;
            const R& sell = t.side == Side::Buy ? m : t;
            Account& buyer = accounts_[buy.acct];
            Account& seller = accounts_[sell.acct];
            if (buy.type == OrderType::Market) {
                buyer.quote.available -= px * q;
            } else {
                buyer.quote.reserved -= buy.price * q;
                buyer.quote.available += (buy.price - px) * q;
            }
            buyer.base.available += q;
            seller.base.reserved -= q;
            seller.quote.available += px * q;

            t.rem -= q;
            m.rem -= q;
            l_->on_trade(Trade{next_trade_++, t.id, m.id, buy.acct, sell.acct, t.side, px, q, t.rem,
                               m.rem});
            if (m.rem == 0) {
                l_->on_filled(OrderFilled{m.id, m.acct});
                book_.erase(book_.begin() + bi);
            }
        }
        if (t.rem == 0) {
            l_->on_filled(OrderFilled{t.id, t.acct});
        } else if (t.type == OrderType::Limit && t.tif == TimeInForce::GTC) {
            book_.push_back(t);
        } else {
            release(t, t.rem);
            l_->on_canceled(OrderCanceled{t.id, t.acct, t.rem,
                                          out_of_funds ? CancelReason::InsufficientFunds
                                                       : CancelReason::Unfilled});
        }
        return t.id;
    }

    ob::EventListener* l_;
    std::vector<ob::Account> accounts_;
    std::vector<R> book_;
    ob::OrderId next_id_ = 1;
    std::uint64_t next_trade_ = 1;
};

}  // namespace testing
