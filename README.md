# Limit Order Book & Matching Engine (C++20)

An in-memory, single-instrument exchange core: a price-time priority matching
engine with account balances, built for low latency and verified against a
naive reference model.

* **Red-black trees** (`std::map`) for sorted price levels, with tree nodes served from a **memory pool**
* **Intrusive doubly linked lists** for the FIFO queue at each price: O(1) add, fill and cancel-from-middle
* **Open-addressing hash map** (linear probing, backward-shift delete) for O(1) average order lookup and cancel by id
* **Preallocated fixed-block pools**: no `malloc` on the matching path; each order is exactly one 64-byte cache line
* **Full order lifecycle**: limit (GTC / IOC) and market orders, partial fills, cancels, self-trade prevention
* **Balance reservation and settlement**: funds locked on entry, buyer and seller balances updated on every fill, price-improvement refunds
* **Tested**: 53 unit tests, a differential stress test against a reference engine, invariant checks over millions of random requests, and sanitizers
* **Benchmarked**: per-request P50/P90/P99/P99.9 latency and throughput, against a std-container baseline

Design rationale and every tradeoff are in **[DESIGN.md](DESIGN.md)**.

## Results

Apple M3, Apple clang 17, `-O3`. Workload: 2M requests (1.8M measured after
warm-up) with about 20k resting orders: 51% passive limits, 8% crossing limits,
3% market orders, 38% cancels of live orders.

| | Optimized | Baseline (std containers) | |
|---|---:|---:|---:|
| Throughput | **~39 M requests/s** (25.7 ns/request) | 15.4 M requests/s (65.1 ns) | **2.5×** |
| Mean latency (with timer overhead) | 35 ns | 71 ns | 2.0× |
| P50 | 42 ns | 83 ns | |
| P99 | 84 ns | 166 ns | |
| P99.9 | 125 ns | 250 ns | |

*Baseline* is the same algorithm built with `-DOB_BASELINE`: `std::allocator`
tree nodes, `new`/`delete` for orders, and `std::unordered_map` for the id index.

> On Apple Silicon the CPU counter advances in ~41.7 ns steps (24 MHz), so
> per-request percentiles are quantized to multiples of ~42 ns. Means and
> throughput are not affected. On x86 Linux the benchmark uses `rdtsc` for
> sub-nanosecond resolution.

## Build and run

Requires a C++20 compiler and nothing else (Make or CMake).

```bash
make test            # 53 unit tests (UBSan on macOS, ASan+UBSan on Linux)
make stress          # differential + at-scale invariant stress test
make stress-release  # longer stress run (2M differential, 5M at scale)
make bench           # optimized vs baseline latency/throughput
make demo            # scripted walkthrough of every order path
```

Or with CMake:

```bash
cmake -S . -B build -DOB_SANITIZE=address,undefined
cmake --build build -j && ctest --test-dir build --output-on-failure
```

## Using the engine

```cpp
#include "ob/matching_engine.hpp"

struct Printer : ob::EventListener {
    void on_trade(const ob::Trade& t) override { /* t.price, t.quantity, t.buyer, t.seller ... */ }
};

Printer printer;
ob::MatchingEngine engine(&printer, ob::BookConfig{.order_capacity = 1 << 20});

auto alice = engine.create_account();
auto bob   = engine.create_account();
engine.deposit(alice, ob::Asset::Base, 100);       // lots
engine.deposit(bob,   ob::Asset::Quote, 100'000);  // price ticks * lots

auto ask = engine.submit_limit(alice, ob::Side::Sell, 101, 10);  // reserves 10 base
engine.submit_market(bob, ob::Side::Buy, 4);                       // trades 4 @ 101
engine.cancel(alice, ask);                                         // releases the other 6
```

The replay tool runs the same operations from a text script:

```
$ ./build/replay examples/demo.txt
> limit 1 buy 101 12
    ACCEPTED  order=6 acct=1 BUY LIMIT GTC px=101 qty=12
    TRADE     #1 10 @ 101 taker=6(BUY) maker=1 buyer=1 seller=0 taker_left=2 maker_left=0
    FILLED    order=1 acct=0
    TRADE     #2 2 @ 101 taker=6(BUY) maker=3 buyer=1 seller=2 taker_left=0 maker_left=3
    FILLED    order=6 acct=1
```

## Layout

```
include/ob/
  types.hpp            fixed-point Price/Qty/Amount, enums
  pool.hpp             FixedBlockPool, ObjectPool<T>, PoolAllocator<T>
  id_map.hpp           open-addressing hash map (order id -> Order*)
  order.hpp            Order (64 B, intrusive links) and PriceLevel (FIFO queue)
  order_book.hpp       OrderBook: RB trees of levels + index + pools
  account.hpp          available / reserved balances
  events.hpp           event structs and EventListener
  matching_engine.hpp  validation, matching, reservation, settlement
src/                   implementations
tests/                 unit tests, ReferenceEngine, stress test
bench/bench.cpp        latency + throughput benchmark
tools/replay.cpp       script-driven CLI
examples/demo.txt      walkthrough script
```
