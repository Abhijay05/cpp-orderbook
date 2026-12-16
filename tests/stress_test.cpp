// Randomized stress testing.
//
// Phase 1 - differential: the optimized MatchingEngine and the naive
//   ReferenceEngine receive the same random request stream (limit / IOC /
//   market / cancel / deposit / invalid input) and must emit byte-identical
//   event streams and end with identical balances. The engine is built with
//   tiny initial capacities so pool growth and hash-map rehashing are exercised.
//
// Phase 2 - invariants at scale: millions of requests on a wide book with
//   periodic full invariant checks (book structure, reservations == resting
//   orders, conservation of both assets), then every remaining order is
//   canceled and the book must be empty with nothing left reserved.
//
// Usage: stress_test [--seed N] [--diff-ops N] [--big-ops N]

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

#include "ob/matching_engine.hpp"
#include "reference_engine.hpp"
#include "test_helpers.hpp"

using namespace ob;

namespace {

struct Options {
    std::uint64_t seed = 42;
    std::size_t diff_ops = 200'000;
    std::size_t big_ops = 1'000'000;
};

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::uint64_t v = std::strtoull(argv[i + 1], nullptr, 10);
        if (!std::strcmp(argv[i], "--seed")) o.seed = v;
        else if (!std::strcmp(argv[i], "--diff-ops")) o.diff_ops = v;
        else if (!std::strcmp(argv[i], "--big-ops")) o.big_ops = v;
        else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            std::exit(2);
        }
    }
    return o;
}

[[noreturn]] void die(const std::string& msg) {
    std::fprintf(stderr, "STRESS FAILURE: %s\n", msg.c_str());
    std::exit(1);
}

bool same(const Balance& a, const Balance& b) {
    return a.available == b.available && a.reserved == b.reserved;
}

// ---------------------------------------------------------------------------
// Phase 1: differential test against the reference model
// ---------------------------------------------------------------------------

void differential(const Options& opt) {
    testing::RecordingListener got, want;
    MatchingEngine engine(&got, BookConfig{8, 2});  // tiny: force pool + map growth
    testing::ReferenceEngine ref(&want);
    std::mt19937_64 rng(opt.seed);
    auto uniform = [&](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };

    constexpr AccountId kAccounts = 6;  // few accounts => frequent self-trade prevention
    for (AccountId i = 0; i < kAccounts; ++i) {
        engine.create_account();
        ref.create_account();
        const Amount base = uniform(0, 3'000), quote = uniform(0, 300'000);
        engine.deposit(i, Asset::Base, base + 1);
        ref.deposit(i, Asset::Base, base + 1);
        engine.deposit(i, Asset::Quote, quote + 1);
        ref.deposit(i, Asset::Quote, quote + 1);
    }

    std::vector<std::pair<OrderId, AccountId>> issued;  // for realistic cancels
    std::size_t trades = 0, rejects = 0, cancels = 0;

    for (std::size_t step = 0; step < opt.diff_ops; ++step) {
        const auto r = uniform(0, 99);
        const AccountId acct = static_cast<AccountId>(uniform(0, kAccounts - 1));
        const Side side = uniform(0, 1) ? Side::Buy : Side::Sell;
        const Price px = uniform(90, 110);  // narrow band => lots of crossing
        const Qty qty = uniform(1, 25);
        std::string what;

        if (r < 40 || r == 99) {
            const TimeInForce tif = r == 99 ? TimeInForce::IOC : TimeInForce::GTC;
            const OrderId a = engine.submit_limit(acct, side, px, qty, tif);
            const OrderId b = ref.submit_limit(acct, side, px, qty, tif);
            if (a != b) die("order id mismatch on limit");
            if (a != kNoOrderId) issued.emplace_back(a, acct);
            what = "limit";
        } else if (r < 50) {
            const OrderId a = engine.submit_limit(acct, side, px, qty, TimeInForce::IOC);
            const OrderId b = ref.submit_limit(acct, side, px, qty, TimeInForce::IOC);
            if (a != b) die("order id mismatch on IOC");
            what = "ioc";
        } else if (r < 60) {
            const OrderId a = engine.submit_market(acct, side, qty * 2);
            const OrderId b = ref.submit_market(acct, side, qty * 2);
            if (a != b) die("order id mismatch on market");
            what = "market";
        } else if (r < 92) {
            if (issued.empty()) continue;
            const std::size_t window = std::min<std::size_t>(issued.size(), 64);
            const auto& [id, owner] = issued[issued.size() - 1 - rng() % window];
            const AccountId who = uniform(0, 99) < 85 ? owner : acct;
            if (engine.cancel(who, id) != ref.cancel(who, id)) die("cancel result mismatch");
            what = "cancel";
        } else if (r < 96) {
            const Asset asset = uniform(0, 1) ? Asset::Base : Asset::Quote;
            const Amount amt = asset == Asset::Base ? uniform(1, 200) : uniform(1, 20'000);
            if (engine.deposit(acct, asset, amt) != ref.deposit(acct, asset, amt)) {
                die("deposit mismatch");
            }
            what = "deposit";
        } else {
            // malformed input: bad price, bad qty or unknown account
            const auto k = uniform(0, 3);
            const Price bad_px = k == 0 ? uniform(-5, 0) : px;
            const Qty bad_qty = k == 1 ? uniform(-5, 0) : (k == 2 ? kMaxQty + 1 : qty);
            const AccountId bad_acct = k == 3 ? kAccounts + 3 : acct;
            const OrderId a = engine.submit_limit(bad_acct, side, bad_px, bad_qty);
            const OrderId b = ref.submit_limit(bad_acct, side, bad_px, bad_qty);
            if (a != b) die("mismatch on invalid input");
            what = "invalid";
        }

        if (got.log != want.log) {
            std::fprintf(stderr, "event streams diverged at step %zu (%s)\n", step, what.c_str());
            std::fprintf(stderr, "--- engine ---\n");
            for (const auto& s : got.log) std::fprintf(stderr, "  %s\n", s.c_str());
            std::fprintf(stderr, "--- reference ---\n");
            for (const auto& s : want.log) std::fprintf(stderr, "  %s\n", s.c_str());
            die("differential mismatch");
        }
        trades += got.trades.size();
        rejects += got.rejected.size();
        cancels += got.canceled.size();
        got.clear();
        want.clear();

        if (step % 1000 == 0 || step + 1 == opt.diff_ops) {
            if (auto err = engine.validate()) die("invariant: " + *err);
            if (engine.book().order_count() != ref.resting()) die("resting order count mismatch");
            for (AccountId i = 0; i < kAccounts; ++i) {
                const Account& a = *engine.account(i);
                const Account& b = *ref.account(i);
                if (!same(a.base, b.base) || !same(a.quote, b.quote)) {
                    die("balance mismatch for account " + std::to_string(i));
                }
            }
        }
    }
    std::printf("differential: %zu requests, %zu trades, %zu rejects, %zu cancels -> identical\n",
                opt.diff_ops, trades, rejects, cancels);
}

// ---------------------------------------------------------------------------
// Phase 2: invariants at scale
// ---------------------------------------------------------------------------

struct LiveTracker : EventListener {
    std::unordered_set<OrderId> resting;
    std::vector<std::pair<OrderId, AccountId>> owners;  // by id - 1
    std::size_t trades = 0;

    void on_accepted(const OrderAccepted& e) override {
        owners.emplace_back(e.order_id, e.account);
        if (e.type == OrderType::Limit && e.tif == TimeInForce::GTC) resting.insert(e.order_id);
    }
    void on_trade(const Trade&) override { ++trades; }
    void on_filled(const OrderFilled& e) override { resting.erase(e.order_id); }
    void on_canceled(const OrderCanceled& e) override { resting.erase(e.order_id); }
};

void at_scale(const Options& opt) {
    LiveTracker live;
    MatchingEngine engine(&live, BookConfig{1024, 64});
    std::mt19937_64 rng(opt.seed ^ 0x5eed);
    auto uniform = [&](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };

    constexpr AccountId kAccounts = 200;
    for (AccountId i = 0; i < kAccounts; ++i) {
        engine.create_account();
        engine.deposit(i, Asset::Base, 50'000'000);
        engine.deposit(i, Asset::Quote, 50'000'000'000);
    }
    const Amount base_supply = engine.total_supply(Asset::Base);
    const Amount quote_supply = engine.total_supply(Asset::Quote);

    Price mid = 10'000;
    std::vector<OrderId> sample;  // recently rested ids for cancels
    std::size_t max_resting = 0;
    const auto t0 = std::chrono::steady_clock::now();

    for (std::size_t step = 0; step < opt.big_ops; ++step) {
        if (step % 128 == 0) mid = std::max<Price>(1'000, mid + uniform(-3, 3));
        const auto r = uniform(0, 99);
        const AccountId acct = static_cast<AccountId>(uniform(0, kAccounts - 1));
        const Side side = uniform(0, 1) ? Side::Buy : Side::Sell;
        const Qty qty = uniform(1, 100);
        if (r < 50) {
            const Price off = uniform(0, 300);
            const Price px = side == Side::Buy ? mid - off + 2 : mid + off - 2;
            const OrderId id = engine.submit_limit(acct, side, px, qty);
            if (id != kNoOrderId) sample.push_back(id);
        } else if (r < 58) {
            engine.submit_market(acct, side, qty);
        } else if (r < 62) {
            engine.submit_limit(acct, side, side == Side::Buy ? mid + 5 : mid - 5, qty,
                                TimeInForce::IOC);
        } else if (!sample.empty()) {
            const std::size_t i = rng() % sample.size();
            const OrderId id = sample[i];
            sample[i] = sample.back();
            sample.pop_back();
            engine.cancel(live.owners[id - 1].second, id);  // may already be filled: fine
        }
        max_resting = std::max(max_resting, engine.book().order_count());
        if (engine.book().order_count() != live.resting.size()) {
            die("book order count disagrees with event stream");
        }
        if (step % 50'000 == 0) {
            if (auto err = engine.validate()) die("invariant at step " + std::to_string(step) + ": " + *err);
        }
    }
    if (auto err = engine.validate()) die("final invariant: " + *err);

    // Drain: cancel everything still resting.
    const std::vector<OrderId> remaining(live.resting.begin(), live.resting.end());
    for (OrderId id : remaining) {
        if (!engine.cancel(live.owners[id - 1].second, id)) die("could not cancel resting order");
    }
    if (engine.book().order_count() != 0) die("book not empty after drain");
    if (engine.book().level_count(Side::Buy) + engine.book().level_count(Side::Sell) != 0) {
        die("levels left after drain");
    }
    for (AccountId i = 0; i < kAccounts; ++i) {
        const Account& a = *engine.account(i);
        if (a.base.reserved != 0 || a.quote.reserved != 0) die("reservation leaked");
    }
    if (engine.total_supply(Asset::Base) != base_supply ||
        engine.total_supply(Asset::Quote) != quote_supply) {
        die("supply changed");
    }
    if (auto err = engine.validate()) die("post-drain invariant: " + *err);

    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("at scale    : %zu requests, %zu trades, peak %zu resting orders, drained "
                "cleanly (%.2fs)\n",
                opt.big_ops, live.trades, max_resting, secs);
}

}  // namespace

int main(int argc, char** argv) {
    const Options opt = parse(argc, argv);
    std::printf("stress test, seed %llu\n", static_cast<unsigned long long>(opt.seed));
    differential(opt);
    at_scale(opt);
    std::printf("PASS\n");
    return 0;
}
