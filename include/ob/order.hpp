#pragma once

#include <cstdint>

#include "ob/types.hpp"

namespace ob {

struct PriceLevel;

// A resting (or incoming) order.
//
// The prev/next links make the order a node of its price level's FIFO queue
// (an intrusive doubly linked list): appending and unlinking are O(1) and need
// no extra allocation, and cancel-by-id goes hash map -> Order* -> unlink.
//
// Order ids are assigned in arrival order and an order only ever joins a queue
// when it arrives, so within a level ascending id == time priority. That is
// why there is no separate timestamp field; dropping it keeps the struct to
// exactly one 64-byte cache line.
struct Order {
    OrderId id = kNoOrderId;
    Price price = 0;  // 0 for market orders
    Qty quantity = 0;   // original quantity
    Qty remaining = 0;  // open quantity
    Order* prev = nullptr;
    Order* next = nullptr;
    PriceLevel* level = nullptr;
    AccountId account = 0;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::GTC;
};

static_assert(sizeof(Order) <= 64, "Order should fit in one cache line");

// All resting orders at one price, oldest first.
struct PriceLevel {
    Price price = 0;
    Qty total_qty = 0;  // sum of remaining over the queue, kept incrementally
    Order* head = nullptr;
    Order* tail = nullptr;
    std::uint32_t count = 0;

    bool empty() const noexcept { return head == nullptr; }

    void push_back(Order* o) noexcept {
        o->prev = tail;
        o->next = nullptr;
        o->level = this;
        if (tail != nullptr) {
            tail->next = o;
        } else {
            head = o;
        }
        tail = o;
        total_qty += o->remaining;
        ++count;
    }

    void unlink(Order* o) noexcept {
        if (o->prev != nullptr) {
            o->prev->next = o->next;
        } else {
            head = o->next;
        }
        if (o->next != nullptr) {
            o->next->prev = o->prev;
        } else {
            tail = o->prev;
        }
        total_qty -= o->remaining;
        --count;
        o->prev = o->next = nullptr;
        o->level = nullptr;
    }
};

}  // namespace ob
