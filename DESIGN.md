# Design notes and tradeoffs

This document explains what the engine does, how it is put together, and the
reasoning (and the alternatives rejected) behind each decision.

## 1. Scope

A single-instrument exchange core (think BTC/USD), in-memory, in C++20:

* **Order types:** limit GTC (rests), limit IOC (fill what crosses now, cancel the rest),
  market (IOC with no price limit).
* **Matching:** strict price-time priority. Trades print at the resting (maker) price.
  Partial fills on both sides.
* **Lifecycle:** accept/reject, trade, fill, cancel (user, unfilled remainder,
  self-trade prevention, out of funds), with an event for every transition.
* **Accounts:** per-account base and quote balances split into *available* and
  *reserved*. Funds are reserved on entry and settled on every fill. Unused
  reservation is released on cancel or price improvement.
* **Tooling:** unit tests, a differential + invariant stress test, a latency
  benchmark against a std-container baseline, and a script-driven replay CLI.

Out of scope on purpose: networking, persistence, multiple instruments, fees.
See section 10.

## 2. Architecture

```
                 requests (submit_limit / submit_market / cancel)
                                   │
                                   ▼
 ┌──────────────────────────── MatchingEngine ─────────────────────────────┐
 │ validate ─► reserve funds ─► match loop ─► settle each fill ─► rest/cancel │
 │      │                          │                 │                       │
 │      ▼                          ▼                 ▼                       │
 │  accounts_ (vector,      OrderBook (data      EventListener               │
 │  dense AccountId)        structures only)     (accepted, rejected,        │
 │                                 │              trade, canceled, filled)   │
 └─────────────────────────────────┼─────────────────────────────────────────┘
                                   ▼
 ┌─────────────────────────────── OrderBook ──────────────────────────────────┐
 │ bids_ : std::map<Price, PriceLevel, greater>  ─┐  red-black trees, nodes   │
 │ asks_ : std::map<Price, PriceLevel, less>     ─┘  from a FixedBlockPool    │
 │ PriceLevel : intrusive doubly linked FIFO of Order*, running total qty    │
 │ index_ : IdMap<Order*> (open addressing)      id ─► Order* for cancel      │
 │ orders_ : ObjectPool<Order, 64>               one cache line per order     │
 └────────────────────────────────────────────────────────────────────────────┘
```

The split is deliberate. `OrderBook` knows how to keep orders sorted and find
them. `MatchingEngine` owns the rules: validation, the matching loop, balances and
events. Each can be reasoned about and tested on its own.

## 3. Data structures

### 3.1 Price levels: red-black tree (`std::map`) with pooled nodes

| Option | Best price | New level | Memory | Notes |
|---|---|---|---|---|
| **`std::map` (RB tree)** ✅ | O(1) (`begin()`) | O(log L) | O(L) | Any price range, stable node addresses |
| Array indexed by price tick | O(1)* | O(1) | O(price range) | *Finding the next best level after one empties needs a scan or bitmap; you must know the price band up front |
| Sorted `std::vector` of levels | O(1) (back) | O(L) shift | O(L) | Very cache-friendly. Good when L is small and activity sits at the touch |
| B-tree / skip list | O(1) | O(log L) | O(L) | Better locality than an RB tree, but more code |

I kept the red-black tree because it is correct for *any* price distribution with
no tuning. Its weak points are pointer chasing and one allocation per node. Two
things soften them:

1. **Nodes come from a pool** (`PoolAllocator` over `FixedBlockPool`), so creating
   or deleting a level never calls `malloc`.
2. **Node addresses are stable**, so each `Order` can hold a raw `PriceLevel*`,
   and the hot path (fill / cancel the head of the best level) never searches the
   tree. When a level empties during matching it is the best level, so it is
   erased through `begin()` in amortized O(1). Only cancelling the last order of
   a non-best level pays the O(log L) search.

If profiling ever showed the tree to be the bottleneck, the next step would be
a price-indexed array around the mid with a tree for outliers. That is the
classic hybrid, and it is listed in future work.

### 3.2 FIFO queue per level: intrusive doubly linked list

| Option | Append | Pop front | Cancel from middle | Extra allocation |
|---|---|---|---|---|
| **Intrusive list (prev/next in `Order`)** ✅ | O(1) | O(1) | O(1) | none |
| `std::list<Order>` | O(1) | O(1) | O(1) via stored iterator | one node per order |
| `std::deque` / ring buffer | O(1) | O(1) | O(n), or lazy tombstones | amortized |
| `std::vector` | O(1) | O(n) | O(n) | amortized |

Cancels make up a large share of real order flow, so O(1) removal from the
middle is required. The intrusive list gets it with no allocation and no
iterator bookkeeping. The cost is 16 bytes of links in every order, which fits
in the 64-byte layout anyway (see 3.5).

### 3.3 Order lookup: custom open-addressing hash map (`IdMap`)

`std::unordered_map` is a hash table of linked nodes: one heap allocation per
insert and a pointer hop per lookup. `IdMap` keeps every slot in one flat array:

* **Fibonacci hashing** (`id * 2^64/φ >> shift`), so sequential ids spread evenly.
* **Linear probing** with load factor ≤ 1/2: probes stay in one or two cache lines.
* **Backward-shift deletion** instead of tombstones. Under the constant
  add/cancel churn of an order book, tombstones would build up and slow every
  probe until a rebuild. Backward shift keeps the table as if the key had never
  been inserted.
* Key 0 means "empty", which is why order ids start at 1.

Alternative considered: ids are engine-assigned and sequential, so a plain
array indexed by `id` (a ring buffer, in practice) would beat any hash. I did not
use it because it ties the index to the id scheme. Client-supplied ids, or ids
that outlive the ring, would break it, while a hash map works for any id. The
hash map is also what the original spec called for.

### 3.4 Memory pools

`FixedBlockPool` hands out fixed-size blocks from big pre-allocated chunks
through an intrusive free list (two pointer moves per allocate/free).

* Chunks are **touched at construction** while building the free list, so page
  faults happen at startup, not on the first order at a new price.
* Freed blocks are reused LIFO, so the next order lands in memory that is
  probably still in cache.
* **When the pool is exhausted it grows by one chunk instead of failing.**
  Tradeoff: one latency spike versus rejecting orders because of an internal
  sizing decision. Pre-size it with `BookConfig` so growth never happens in
  steady state. The stress test starts with tiny capacities to exercise growth.
* Memory goes back to the OS only when the book is destroyed. That is fine for
  a long-running engine with bounded working-set size.

`PoolAllocator<T>` adapts the pool to the standard allocator interface so
`std::map` uses it for its nodes. Requests that do not fit (arrays, oversized or
over-aligned types) fall back to `operator new`, so the allocator is always
correct, just not always pooled. A unit test checks that tree nodes really are
served by the pool.

### 3.5 `Order` layout: exactly one cache line

```
id 8 | price 8 | quantity 8 | remaining 8 | prev 8 | next 8 | level 8 | account 4 | side/type/tif 3  → 64 B
```

No timestamp field is needed. Ids are assigned in arrival order and an order
only joins a queue on arrival, so **ascending id within a level is time
priority**. The validator checks exactly that. Orders are pool-allocated at
64-byte alignment, so an order never straddles two cache lines.

Incoming orders live on the stack during matching and are copied into the
pool only if they rest. IOC and market orders never touch the pool or the index.

## 4. Numbers: fixed-point integers

Prices are `int64` ticks, quantities `int64` lots, quote amounts `price × qty`.
There is no floating point anywhere near money: no rounding drift, and exact
equality checks in tests are meaningful.

Overflow is ruled out by construction rather than checked at runtime:

* `price ≤ 1e9` and `qty ≤ 1e9`, so any notional is at most 1e18 < 2^63.
* Deposits are refused if they would push an asset's **total supply** past
  `INT64_MAX`. Trades only move existing funds between accounts, so no single
  balance can ever overflow.

## 5. Matching rules

* The best opposite level is always the front of its tree. Within a level the
  head of the queue goes first.
* **Trade price = maker price.** A buy limit at 105 that meets a resting ask at
  102 trades at 102.
* The matching loop ends when the taker is filled, the book side is empty, the
  best price no longer crosses (limit), or a market buy runs out of money.
* Remainder handling: GTC limit rests. IOC limit and market orders are
  canceled with reason `Unfilled` (or `InsufficientFunds` for a market buy that
  ran dry).
* **Self-trade prevention, cancel-resting policy.** If the next maker belongs
  to the taker's own account, the resting order is canceled (with its funds
  released) and matching continues. Alternatives: cancel the taker, cancel both,
  or decrement both. Cancel-resting is the common exchange default, and it never
  silently drops the new intent.
* **Validation order** is fixed (account → price → qty → funds), so a request
  with several problems always gets the same reason. Rejected requests do not
  use up an order id.

## 6. Balances: reservation and settlement

Every account has `{available, reserved}` for base and quote.

| Event | Buyer (quote) | Buyer (base) | Seller (base) | Seller (quote) |
|---|---|---|---|---|
| Buy limit accepted | available → reserved: `limit × qty` | | | |
| Sell accepted | | | available → reserved: `qty` | |
| Fill of q at price p | reserved −= `limit × q`; available += `(limit − p) × q` (refund) | available += q | reserved −= q | available += `p × q` |
| Cancel / IOC remainder | reserved → available: `limit × remaining` | | reserved → available: `remaining` | |

Why reserve at entry rather than check at match time: a resting order is a
promise to the rest of the market. If its funds could be spent or withdrawn
elsewhere, a fill could fail halfway through and the engine would have to
unwind trades. Reserving makes every fill infallible. `withdraw()` can only
touch `available`.

**Market buys are the awkward case:** the cost is unknown until the order
walks the book, so there is nothing exact to reserve. Options considered:

1. Reserve the account's entire quote balance, release the rest afterwards.
   Simple, but it briefly locks unrelated funds.
2. Make market buys specify a quote budget ("spend up to $X") instead of a
   quantity. That is clean, but it is a different order type.
3. **Check affordability fill by fill (chosen).** Before each fill, cap the
   quantity at `available / price`, and stop with `InsufficientFunds` when the
   account cannot afford one more lot. This is safe *only because* matching is
   single-threaded and the whole order runs atomically. Nothing else can spend
   the funds between two fills.

The validator proves the accounting after every batch of stress steps:
for each account `quote.reserved == Σ price × remaining` over its resting buys and
`base.reserved == Σ remaining` over its resting sells. No balance is negative,
and total supply of both assets equals deposits minus withdrawals.

## 7. Threading model

The engine is **single-threaded and deterministic**, like the LMAX disruptor
design: one thread owns the book and processes requests to completion in
order.

* No locks, no atomics, no false sharing on the hot path.
* The same input always produces the same output, which makes replay,
  differential testing and debugging possible.
* Fill-by-fill funds checks (section 6) are correct for free.

Scaling past one core would mean **one engine per instrument**, each on its own
thread, fed by an SPSC ring buffer from a gateway thread. The catch is that
balances are shared across instruments (your USD funds every USD pair), so
reservation would have to move to a separate risk/account service that sits in
front of the per-instrument engines and grants buying power per instrument.
That is a big design change and out of scope here.

Events go out through a virtual `EventListener`. One indirect, well-predicted
call per event is cheap, and it keeps the engine a normal compiled library. A
template-parameter listener would remove even that, at the cost of making
everything header-only.

## 8. Testing strategy

| Layer | What it proves |
|---|---|
| **Unit tests** (53, `tests/test_*.cpp`) | Pool and allocator behaviour; hash-map correctness including wrap-around clusters and backward shift; price-time priority; partial fills; sweeps; IOC; market orders; cancels at head, middle and tail; owner checks; self-trade prevention; validation; exact balance arithmetic for every settlement path; overflow bounds |
| **Differential test** (`tests/stress_test.cpp`, phase 1) | 200k+ random requests (limits, IOC, market, cancels incl. wrong-owner and stale ids, deposits, malformed input) go to the optimized engine and to `ReferenceEngine`, a ~200-line naive model with a flat vector and linear scans. **Event streams must be identical** after every request, and balances must match. The engine starts with tiny pools, so growth and rehash paths are covered |
| **Invariants at scale** (phase 2) | Millions of requests on a wide book, with a full structural and accounting check every 50k requests. Every remaining order is then canceled, and the book must be empty, nothing reserved, and supply unchanged |
| **Sanitizers** | Tests and stress run under UBSan everywhere and ASan + UBSan on Linux CI. (ASan hangs at startup with Apple clang 17 on macOS 26, even for an empty program, so the Makefile defaults to UBSan there) |

Why a differential test: hand-written tests only cover the cases I thought
of. The reference model is too simple to hide a pointer or bookkeeping bug, so
any mismatch is a bug in the clever data structures.

## 9. Benchmark methodology

`bench/bench.cpp`:

1. **Generate** a seeded workload: about 51% passive limits (geometric distance
   from a drifting mid, so liquidity clusters near the touch), 8% crossing limits,
   3% market orders, 38% cancels. The add/cancel ratio steers the book towards
   about 20k resting orders. The workload is run once with a tracking listener
   so **every cancel targets a live order**, and the request list is recorded.
2. **Latency:** replay the recorded list on a fresh engine and time every
   request individually. The first 200k requests are warm-up and are not recorded.
3. **Throughput:** replay again with no per-request timers. Best of 3.
4. Build the same source twice: optimized, and `-DOB_BASELINE` (std::allocator
   tree nodes, `new`/`delete` orders, `std::unordered_map` index). Same
   algorithm, so the difference is purely the memory layout.

**Timer caveat.** The benchmark reads the CPU counter directly (`rdtsc` on
x86, `cntvct_el0` on ARM). On Apple Silicon that counter advances in about
41.7 ns steps (24 MHz), which is slower than a typical request. So on a Mac,
**per-request percentiles are quantized to multiples of about 42 ns**. Means and
throughput are exact, because quantization averages out. On x86 Linux the TSC
gives sub-nanosecond resolution. The benchmark prints the measured resolution
so this is never hidden.

## 10. What changed from the original spec, and why

The original resume description: RB trees for price levels, doubly linked
lists for FIFO queues, hash maps for O(1) lookup and cancel, price-time
priority, limit and market orders, partial fills, cancellations, balance
reservation, settlement, preallocated memory pools, unit and stress tests,
P50/P99 benchmarks. All of it is implemented. These are the deliberate
changes and additions:

| Change | Why |
|---|---|
| Lists are **intrusive** (links inside `Order`) rather than a list container | Removes one allocation and one pointer hop per order; O(1) cancel without stored iterators |
| Hash map is a **custom open-addressing table** | Flat memory, no per-insert allocation, no tombstone decay under churn |
| The pool also backs the **RB tree's nodes** (custom allocator), not just orders | Without this, every new price level would still call `malloc` |
| **Engine-assigned sequential ids** double as the time-priority stamp | 64-byte orders, no clock reads, deterministic replay |
| **Market buys checked fill by fill** instead of reserved up front | Their cost is unknown in advance (section 6) |
| Added **IOC limit orders** and **self-trade prevention** | Standard exchange behaviour, and more lifecycle paths to test |
| **Fixed-point int64** with overflow ruled out by bounds and a supply cap | Exact money arithmetic |
| Added a **differential reference model** and a **std-container baseline** benchmark | Proves correctness of the optimized structures and measures what they buy |

## 11. Not done (natural next steps)

* Order amend (reduce quantity keeping priority; price change = cancel/replace).
* FOK, post-only, stop and iceberg orders.
* Multiple instruments, with a shared risk/balance service (section 7).
* Write-ahead journal of requests for crash recovery (determinism makes replay
  recovery straightforward).
* Price-indexed array near the mid for O(1) level access (section 3.1).
* Network gateway (e.g. TCP/binary protocol) and market-data feed of book deltas.
