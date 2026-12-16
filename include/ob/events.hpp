#pragma once

#include <cstdint>

#include "ob/types.hpp"

namespace ob {

enum class RequestKind : std::uint8_t { NewOrder, Cancel };

struct OrderAccepted {
    OrderId order_id;
    AccountId account;
    Side side;
    OrderType type;
    TimeInForce tif;
    Price price;  // 0 for market orders
    Qty quantity;
};

struct OrderRejected {
    RequestKind request;
    OrderId order_id;  // kNoOrderId for a rejected new order; the target id for a cancel
    AccountId account;
    RejectReason reason;
};

struct Trade {
    std::uint64_t trade_id;
    OrderId taker_order_id;
    OrderId maker_order_id;
    AccountId buyer;
    AccountId seller;
    Side taker_side;
    Price price;  // always the maker's (resting) price
    Qty quantity;
    Qty taker_remaining;
    Qty maker_remaining;
};

struct OrderCanceled {
    OrderId order_id;
    AccountId account;
    Qty canceled_quantity;
    CancelReason reason;
};

struct OrderFilled {
    OrderId order_id;
    AccountId account;
};

// Receives every engine event synchronously, in order, on the matching thread.
//
// Virtual dispatch costs one indirect (well predicted) call per event; the
// alternative, a template parameter, would make the whole engine header-only
// and the listener a compile-time choice. Default handlers do nothing.
class EventListener {
public:
    virtual ~EventListener() = default;
    virtual void on_accepted(const OrderAccepted&) {}
    virtual void on_rejected(const OrderRejected&) {}
    virtual void on_trade(const Trade&) {}
    virtual void on_canceled(const OrderCanceled&) {}
    virtual void on_filled(const OrderFilled&) {}
};

}  // namespace ob
