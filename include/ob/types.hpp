#pragma once

#include <cstdint>
#include <string_view>

namespace ob {

// All prices and quantities are fixed-point integers: no floating point ever
// touches money. A price is a number of ticks, a quantity a number of lots, and
// a quote-currency amount is price * qty (ticks * lots).
using Price = std::int64_t;
using Qty = std::int64_t;
using Amount = std::int64_t;
using OrderId = std::uint64_t;
using AccountId = std::uint32_t;

// Bounds chosen so that price * qty <= 1e18 always fits in an int64.
inline constexpr Price kMaxPrice = 1'000'000'000;
inline constexpr Qty kMaxQty = 1'000'000'000;
inline constexpr OrderId kNoOrderId = 0;

enum class Side : std::uint8_t { Buy, Sell };
enum class OrderType : std::uint8_t { Limit, Market };
enum class TimeInForce : std::uint8_t { GTC, IOC };
enum class Asset : std::uint8_t { Base, Quote };

enum class RejectReason : std::uint8_t {
    UnknownAccount,
    InvalidPrice,
    InvalidQuantity,
    InsufficientFunds,
    UnknownOrder,
    NotOrderOwner,
};

enum class CancelReason : std::uint8_t {
    UserRequested,        // explicit cancel
    Unfilled,             // IOC / market remainder after the book ran out or stopped crossing
    SelfTradePrevention,  // resting order canceled because the taker had the same owner
    InsufficientFunds,    // market buy ran out of quote balance mid-sweep
};

constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }

constexpr std::string_view to_string(Side s) noexcept { return s == Side::Buy ? "BUY" : "SELL"; }
constexpr std::string_view to_string(OrderType t) noexcept {
    return t == OrderType::Limit ? "LIMIT" : "MARKET";
}
constexpr std::string_view to_string(TimeInForce t) noexcept {
    return t == TimeInForce::GTC ? "GTC" : "IOC";
}
constexpr std::string_view to_string(Asset a) noexcept { return a == Asset::Base ? "BASE" : "QUOTE"; }

constexpr std::string_view to_string(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::UnknownAccount: return "UnknownAccount";
        case RejectReason::InvalidPrice: return "InvalidPrice";
        case RejectReason::InvalidQuantity: return "InvalidQuantity";
        case RejectReason::InsufficientFunds: return "InsufficientFunds";
        case RejectReason::UnknownOrder: return "UnknownOrder";
        case RejectReason::NotOrderOwner: return "NotOrderOwner";
    }
    return "?";
}

constexpr std::string_view to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequested: return "UserRequested";
        case CancelReason::Unfilled: return "Unfilled";
        case CancelReason::SelfTradePrevention: return "SelfTradePrevention";
        case CancelReason::InsufficientFunds: return "InsufficientFunds";
    }
    return "?";
}

}  // namespace ob
