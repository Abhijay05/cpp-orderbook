// Latency / throughput benchmark.
//
// 1. Generate: a seeded synthetic order flow (passive limits around a drifting
//    mid, aggressive limits that cross, market orders, cancels of live orders)
//    is run once through an engine with a tracking listener so every cancel
//    targets an order that is actually resting. The resulting request list is
//    recorded.
// 2. Latency: the recorded requests are replayed on a fresh engine and every
//    request is timed individually (warm-up requests are not recorded).
// 3. Throughput: replayed again on another fresh engine with no per-request
//    timers, timing only the whole run.
//
// Build twice from the same source: normally (pools + flat hash map) and with
// -DOB_BASELINE (std::allocator map nodes, new/delete orders,
// std::unordered_map index) to measure what the custom memory layout buys.
//
// Usage: bench [--ops N] [--warmup N] [--seed N]

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <unordered_map>
#include <vector>

#include "ob/matching_engine.hpp"

using namespace ob;
using Clock = std::chrono::steady_clock;

namespace {

enum class Kind : std::uint8_t { Passive, Aggressive, Market, Cancel };
constexpr const char* kKindNames[] = {"limit (rests)", "limit (crosses)", "market", "cancel"};
constexpr std::size_t kKinds = 4;

struct Request {
    Kind kind;
    Side side;
    AccountId account;
    Price price;
    Qty qty;
    OrderId target;
};

struct Options {
    std::size_t ops = 2'000'000;
    std::size_t warmup = 200'000;
    std::uint64_t seed = 7;
};

constexpr AccountId kAccounts = 1'000;
constexpr std::size_t kTargetResting = 20'000;  // steady-state book size

BookConfig book_config() { return BookConfig{1 << 17, 1 << 12}; }

void fund(MatchingEngine& e) {
    for (AccountId i = 0; i < kAccounts; ++i) {
        e.create_account();
        e.deposit(i, Asset::Base, 1'000'000'000'000);
        e.deposit(i, Asset::Quote, 1'000'000'000'000'000);
    }
}

void apply(MatchingEngine& e, const Request& r) {
    switch (r.kind) {
        case Kind::Passive:
        case Kind::Aggressive: e.submit_limit(r.account, r.side, r.price, r.qty); break;
        case Kind::Market: e.submit_market(r.account, r.side, r.qty); break;
        case Kind::Cancel: e.cancel(r.account, r.target); break;
    }
}

// Tracks which orders are resting so generated cancels hit live orders.
struct Tracker : EventListener {
    std::vector<OrderId> live;
    std::unordered_map<OrderId, std::pair<std::size_t, AccountId>> where;
    std::size_t trades = 0;

    void on_accepted(const OrderAccepted& e) override {
        if (e.type == OrderType::Limit) {
            where.emplace(e.order_id, std::make_pair(live.size(), e.account));
            live.push_back(e.order_id);
        }
    }
    void on_trade(const Trade&) override { ++trades; }
    void on_filled(const OrderFilled& e) override { drop(e.order_id); }
    void on_canceled(const OrderCanceled& e) override { drop(e.order_id); }

    void drop(OrderId id) {
        auto it = where.find(id);
        if (it == where.end()) return;
        const std::size_t i = it->second.first;
        where.erase(it);
        if (i + 1 != live.size()) {
            live[i] = live.back();
            where[live[i]].first = i;
        }
        live.pop_back();
    }
};

struct Counter : EventListener {
    std::size_t trades = 0;
    void on_trade(const Trade&) override { ++trades; }
};

std::vector<Request> generate(const Options& opt, std::size_t& trades_out) {
    Tracker tracker;
    MatchingEngine engine(&tracker, book_config());
    fund(engine);

    std::mt19937_64 rng(opt.seed);
    auto uniform = [&](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };
    std::geometric_distribution<int> depth_offset(0.08);  // most liquidity near the touch

    Price mid = 100'000;
    std::vector<Request> out;
    out.reserve(opt.ops);
    while (out.size() < opt.ops) {
        if (out.size() % 64 == 0) mid += uniform(-1, 1);
        Request r{};
        r.account = static_cast<AccountId>(uniform(0, kAccounts - 1));
        r.side = uniform(0, 1) ? Side::Buy : Side::Sell;
        r.qty = uniform(1, 100);
        // ~8% crossing limits, ~3% market orders; the rest is passive adds and
        // cancels, with the add/cancel balance steering the book towards
        // kTargetResting orders (real books are mostly adds and cancels).
        const auto roll = uniform(0, 99);
        const bool book_small = tracker.live.size() < kTargetResting;
        if (tracker.live.empty()) {
            r.kind = Kind::Passive;
        } else if (roll < 8) {
            r.kind = Kind::Aggressive;
        } else if (roll < 11) {
            r.kind = Kind::Market;
        } else if (roll < (book_small ? 62 : 50)) {
            r.kind = Kind::Passive;
        } else {
            r.kind = Kind::Cancel;
        }

        if (r.kind == Kind::Passive) {
            const Price off = 1 + std::min(depth_offset(rng), 200);
            r.price = r.side == Side::Buy ? mid - off : mid + off;
        } else if (r.kind == Kind::Aggressive) {  // crosses a few ticks into the book
            const Price through = uniform(1, 4);
            r.price = r.side == Side::Buy ? mid + through : mid - through;
        } else if (r.kind == Kind::Market) {
            r.qty = uniform(1, 50);
        } else {
            r.kind = Kind::Cancel;
            const OrderId id = tracker.live[static_cast<std::size_t>(rng() % tracker.live.size())];
            r.target = id;
            r.account = tracker.where.at(id).second;
        }
        apply(engine, r);
        out.push_back(r);
    }
    trades_out = tracker.trades;
    return out;
}

struct Stats {
    std::size_t n = 0;
    double mean = 0, p50 = 0, p90 = 0, p99 = 0, p999 = 0, max = 0;  // nanoseconds
};

Stats summarize(std::vector<std::int64_t>& ticks, double ns_per_tick) {
    Stats s;
    s.n = ticks.size();
    if (ticks.empty()) return s;
    std::sort(ticks.begin(), ticks.end());
    auto pct = [&](double p) {
        const auto i = static_cast<std::size_t>(p * static_cast<double>(ticks.size() - 1));
        return static_cast<double>(ticks[i]) * ns_per_tick;
    };
    double sum = 0;
    for (auto x : ticks) sum += static_cast<double>(x);
    s.mean = sum / static_cast<double>(ticks.size()) * ns_per_tick;
    s.p50 = pct(0.50);
    s.p90 = pct(0.90);
    s.p99 = pct(0.99);
    s.p999 = pct(0.999);
    s.max = static_cast<double>(ticks.back()) * ns_per_tick;
    return s;
}

std::int64_t ns(Clock::duration d) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
}

// Per-request timer. Reads the CPU's counter directly where possible: much
// cheaper than a clock_gettime-style call, so it perturbs the measurement less.
//  * x86-64 : TSC (rdtsc), typically ~0.3 ns per tick.
//  * AArch64: generic timer cntvct_el0. NOTE: on Apple Silicon it advances
//             at 24 MHz (41.7 ns steps, even when scaled to report 1 GHz), so
//             individual measurements are quantized there; means are not.
//  * other  : std::chrono::steady_clock.
struct Timer {
    static std::uint64_t stamp() noexcept {
#if defined(__x86_64__)
        std::uint32_t lo, hi;
        asm volatile("lfence\n\trdtsc" : "=a"(lo), "=d"(hi)::"memory");
        return (static_cast<std::uint64_t>(hi) << 32) | lo;
#elif defined(__aarch64__)
        std::uint64_t v;
        asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v)::"memory");
        return v;
#else
        return static_cast<std::uint64_t>(ns(Clock::now().time_since_epoch()));
#endif
    }

    static const char* name() noexcept {
#if defined(__x86_64__)
        return "rdtsc";
#elif defined(__aarch64__)
        return "cntvct_el0";
#else
        return "steady_clock";
#endif
    }

    // Nanoseconds per tick, calibrated against steady_clock.
    static double calibrate() {
        const auto c0 = Clock::now();
        const std::uint64_t t0 = stamp();
        while (Clock::now() - c0 < std::chrono::milliseconds(200)) {
        }
        const std::uint64_t t1 = stamp();
        const auto c1 = Clock::now();
        return static_cast<double>(ns(c1 - c0)) / static_cast<double>(t1 - t0);
    }
};

// Typical step the counter actually takes (the most common non-zero
// increment). A counter can report a 1 GHz frequency yet advance in larger
// jumps (Apple Silicon: ~41.7 ns).
double effective_resolution_ticks() {
    std::unordered_map<std::uint64_t, int> histogram;
    for (int i = 0; i < 100'000; ++i) {
        const std::uint64_t a = Timer::stamp();
        std::uint64_t b = Timer::stamp();
        while (b == a) b = Timer::stamp();
        ++histogram[b - a];
    }
    std::uint64_t mode = 1;
    int best = 0;
    for (const auto& [step, count] : histogram) {
        if (count > best) {
            best = count;
            mode = step;
        }
    }
    return static_cast<double>(mode);
}

// Cost of back-to-back stamp() calls (the floor every measurement includes).
double timer_overhead_ticks() {
    std::vector<std::int64_t> d(200'000);
    for (auto& x : d) {
        const std::uint64_t a = Timer::stamp();
        const std::uint64_t b = Timer::stamp();
        x = static_cast<std::int64_t>(b - a);
    }
    double sum = 0;
    for (auto x : d) sum += static_cast<double>(x);
    return sum / static_cast<double>(d.size());
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::uint64_t v = std::strtoull(argv[i + 1], nullptr, 10);
        if (!std::strcmp(argv[i], "--ops")) opt.ops = v;
        else if (!std::strcmp(argv[i], "--warmup")) opt.warmup = v;
        else if (!std::strcmp(argv[i], "--seed")) opt.seed = v;
    }
    opt.warmup = std::min(opt.warmup, opt.ops / 2);

#ifdef OB_BASELINE
    std::printf("variant  : BASELINE (std::map + std::allocator, new/delete, std::unordered_map)\n");
#else
    std::printf("variant  : OPTIMIZED (pooled std::map nodes, pooled orders, open-addressing index)\n");
#endif
    std::size_t gen_trades = 0;
    const std::vector<Request> reqs = generate(opt, gen_trades);
    std::size_t mix[kKinds] = {};
    for (const auto& r : reqs) ++mix[static_cast<std::size_t>(r.kind)];
    std::printf("workload : %zu requests (%zu warm-up), %zu trades, seed %llu\n", reqs.size(),
                opt.warmup, gen_trades, static_cast<unsigned long long>(opt.seed));
    std::printf("mix      : ");
    for (std::size_t k = 0; k < kKinds; ++k) {
        std::printf("%s %.1f%%%s", kKindNames[k], 100.0 * static_cast<double>(mix[k]) / static_cast<double>(reqs.size()),
                    k + 1 < kKinds ? ", " : "\n");
    }

    const double ns_per_tick = Timer::calibrate();
    const double overhead = timer_overhead_ticks() * ns_per_tick;
    const double resolution = effective_resolution_ticks() * ns_per_tick;
    std::printf("timer    : %s, effective resolution %.1f ns, back-to-back overhead %.1f ns "
                "(included below)\n",
                Timer::name(), resolution, overhead);
    if (resolution > 5.0) {
        std::printf("           per-request values are quantized to ~%.0f ns steps on this "
                    "machine; means and throughput are not\n",
                    resolution);
    }
    std::printf("\n");

    // --- per-request latency -------------------------------------------------
    std::vector<std::int64_t> by_kind[kKinds];
    std::vector<std::int64_t> all;
    all.reserve(reqs.size());
    for (auto& v : by_kind) v.reserve(reqs.size() / 2);
    {
        Counter counter;
        MatchingEngine engine(&counter, book_config());
        fund(engine);
        for (std::size_t i = 0; i < reqs.size(); ++i) {
            const std::uint64_t t0 = Timer::stamp();
            apply(engine, reqs[i]);
            const std::uint64_t t1 = Timer::stamp();
            if (i >= opt.warmup) {
                const auto d = static_cast<std::int64_t>(t1 - t0);
                all.push_back(d);
                by_kind[static_cast<std::size_t>(reqs[i].kind)].push_back(d);
            }
        }
        if (counter.trades != gen_trades) {
            std::fprintf(stderr, "replay diverged from generation (%zu vs %zu trades)\n",
                         counter.trades, gen_trades);
            return 1;
        }
    }

    std::printf("%-16s %9s %8s %8s %8s %8s %8s %10s   (ns)\n", "request", "count", "mean", "p50",
                "p90", "p99", "p99.9", "max");
    auto row = [](const char* name, Stats s) {
        std::printf("%-16s %9zu %8.1f %8.1f %8.1f %8.1f %8.1f %10.0f\n", name, s.n, s.mean, s.p50,
                    s.p90, s.p99, s.p999, s.max);
    };
    for (std::size_t k = 0; k < kKinds; ++k) row(kKindNames[k], summarize(by_kind[k], ns_per_tick));
    row("ALL", summarize(all, ns_per_tick));

    // --- throughput ----------------------------------------------------------
    double best_rate = 0;
    for (int rep = 0; rep < 3; ++rep) {
        MatchingEngine engine(nullptr, book_config());
        fund(engine);
        const auto t0 = Clock::now();
        for (const auto& r : reqs) apply(engine, r);
        const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
        best_rate = std::max(best_rate, static_cast<double>(reqs.size()) / secs);
    }
    std::printf("\nthroughput: %.2f M requests/s (best of 3, no per-request timers, %.1f ns/request)\n",
                best_rate / 1e6, 1e9 / best_rate);
    return 0;
}
