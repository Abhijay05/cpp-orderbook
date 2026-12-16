#pragma once

#include "ob/types.hpp"

namespace ob {

// available: free to trade or withdraw.
// reserved : locked behind resting/in-flight orders; only fills and cancels
//            move funds out of it.
struct Balance {
    Amount available = 0;
    Amount reserved = 0;

    Amount total() const noexcept { return available + reserved; }
};

struct Account {
    Balance base;   // the traded asset (e.g. BTC), in lots
    Balance quote;  // the pricing asset (e.g. USD), in ticks * lots

    Balance& of(Asset a) noexcept { return a == Asset::Base ? base : quote; }
    const Balance& of(Asset a) const noexcept { return a == Asset::Base ? base : quote; }
};

}  // namespace ob
