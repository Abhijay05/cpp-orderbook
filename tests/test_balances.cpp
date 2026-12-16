// Balance reservation and trade settlement.

#include <limits>

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace ob;
using testing::Fixture;

namespace {
constexpr Side Buy = Side::Buy;
constexpr Side Sell = Side::Sell;
}  // namespace

TEST(limit_buy_reserves_price_times_qty_quote) {
    Fixture f;
    const AccountId b = f.trader(0, 10'000);
    f.engine.submit_limit(b, Buy, 100, 10);
    CHECK_EQ(f.quote(b).available, Amount{9'000});
    CHECK_EQ(f.quote(b).reserved, Amount{1'000});
    CHECK(f.valid());
}

TEST(limit_sell_reserves_base_qty) {
    Fixture f;
    const AccountId s = f.trader(50, 0);
    f.engine.submit_limit(s, Sell, 100, 10);
    CHECK_EQ(f.base(s).available, Amount{40});
    CHECK_EQ(f.base(s).reserved, Amount{10});
}

TEST(insufficient_funds_rejects_and_changes_nothing) {
    Fixture f;
    const AccountId b = f.trader(5, 999);
    CHECK_EQ(f.engine.submit_limit(b, Buy, 100, 10), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(b, Sell, 100, 6), kNoOrderId);
    CHECK_EQ(f.engine.submit_market(b, Sell, 6), kNoOrderId);
    REQUIRE(f.events.rejected.size() == 3);
    for (const auto& r : f.events.rejected) CHECK(r.reason == RejectReason::InsufficientFunds);
    CHECK_EQ(f.quote(b).available, Amount{999});
    CHECK_EQ(f.base(b).available, Amount{5});
    CHECK(f.engine.book().order_count() == 0);
}

TEST(exact_funds_are_enough) {
    Fixture f;
    const AccountId b = f.trader(0, 1'000);
    CHECK(f.engine.submit_limit(b, Buy, 100, 10) != kNoOrderId);
    CHECK_EQ(f.quote(b).available, Amount{0});
}

TEST(fill_settles_both_sides) {
    Fixture f;
    const AccountId s = f.trader(10, 0), b = f.trader(0, 1'000);
    f.engine.submit_limit(s, Sell, 100, 10);
    f.engine.submit_limit(b, Buy, 100, 10);

    CHECK_EQ(f.base(b).available, Amount{10});
    CHECK_EQ(f.quote(b).available, Amount{0});
    CHECK_EQ(f.quote(b).reserved, Amount{0});
    CHECK_EQ(f.quote(s).available, Amount{1'000});
    CHECK_EQ(f.base(s).available, Amount{0});
    CHECK_EQ(f.base(s).reserved, Amount{0});
    CHECK(f.valid());
}

TEST(buyer_gets_price_improvement_refunded) {
    Fixture f;
    const AccountId s = f.trader(10, 0), b = f.trader(0, 1'000);
    f.engine.submit_limit(s, Sell, 95, 10);
    f.engine.submit_limit(b, Buy, 100, 10);  // willing to pay 100, fills at 95

    CHECK_EQ(f.quote(b).available, Amount{50});
    CHECK_EQ(f.quote(b).reserved, Amount{0});
    CHECK_EQ(f.quote(s).available, Amount{950});
    CHECK(f.valid());
}

TEST(partial_fill_keeps_remaining_reservation) {
    Fixture f;
    const AccountId s = f.trader(4, 0), b = f.trader(0, 1'000);
    f.engine.submit_limit(s, Sell, 100, 4);
    f.engine.submit_limit(b, Buy, 100, 10);

    CHECK_EQ(f.base(b).available, Amount{4});
    CHECK_EQ(f.quote(b).available, Amount{0});
    CHECK_EQ(f.quote(b).reserved, Amount{600});  // 6 still resting at 100
    CHECK_EQ(f.quote(s).available, Amount{400});
    CHECK(f.valid());
}

TEST(resting_buy_settles_at_its_own_price_when_hit) {
    Fixture f;
    const AccountId b = f.trader(0, 1'000), s = f.trader(10, 0);
    f.engine.submit_limit(b, Buy, 100, 10);
    f.engine.submit_limit(s, Sell, 90, 10);  // seller asked 90 but the resting bid is 100

    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].price, Price{100});
    CHECK_EQ(f.quote(b).reserved, Amount{0});
    CHECK_EQ(f.quote(b).available, Amount{0});
    CHECK_EQ(f.base(b).available, Amount{10});
    CHECK_EQ(f.quote(s).available, Amount{1'000});
    CHECK(f.valid());
}

TEST(cancel_releases_reservation) {
    Fixture f;
    const AccountId a = f.trader(10, 1'000);
    const OrderId buy = f.engine.submit_limit(a, Buy, 100, 10);
    const OrderId sell = f.engine.submit_limit(a, Sell, 200, 10);
    CHECK_EQ(f.quote(a).available, Amount{0});
    CHECK_EQ(f.base(a).available, Amount{0});
    f.engine.cancel(a, buy);
    f.engine.cancel(a, sell);
    CHECK_EQ(f.quote(a).available, Amount{1'000});
    CHECK_EQ(f.quote(a).reserved, Amount{0});
    CHECK_EQ(f.base(a).available, Amount{10});
    CHECK_EQ(f.base(a).reserved, Amount{0});
}

TEST(ioc_remainder_is_released) {
    Fixture f;
    const AccountId s = f.trader(2, 0), b = f.trader(0, 1'000);
    f.engine.submit_limit(s, Sell, 100, 2);
    f.engine.submit_limit(b, Buy, 100, 10, TimeInForce::IOC);
    CHECK_EQ(f.quote(b).reserved, Amount{0});
    CHECK_EQ(f.quote(b).available, Amount{800});
    CHECK_EQ(f.base(b).available, Amount{2});
    CHECK(f.valid());
}

TEST(market_buy_stops_when_funds_run_out) {
    Fixture f;
    const AccountId s = f.trader(10, 0), b = f.trader(0, 350);
    f.engine.submit_limit(s, Sell, 100, 10);
    const OrderId m = f.engine.submit_market(b, Buy, 10);

    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].quantity, Qty{3});
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].order_id, m);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{7});
    CHECK(f.events.canceled[0].reason == CancelReason::InsufficientFunds);
    CHECK_EQ(f.quote(b).available, Amount{50});
    CHECK_EQ(f.base(b).available, Amount{3});
    CHECK_EQ(f.engine.book().find(1)->remaining, Qty{7});
    CHECK(f.valid());
}

TEST(market_buy_budget_spans_price_levels) {
    Fixture f;
    const AccountId s = f.trader(7, 0), b = f.trader(0, 650);
    f.engine.submit_limit(s, Sell, 100, 2);
    f.engine.submit_limit(s, Sell, 200, 5);
    f.engine.submit_market(b, Buy, 10);
    // 2 @ 100 = 200 spent, 450 left -> 2 @ 200 = 400 spent, 50 left -> stop
    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[1].quantity, Qty{2});
    CHECK_EQ(f.quote(b).available, Amount{50});
    CHECK_EQ(f.base(b).available, Amount{4});
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{6});
    CHECK(f.valid());
}

TEST(market_buy_with_no_quote_is_canceled_not_rejected) {
    Fixture f;
    const AccountId s = f.trader(5, 0), b = f.trader(0, 0);
    f.engine.submit_limit(s, Sell, 100, 5);
    f.engine.submit_market(b, Buy, 1);
    CHECK(f.events.trades.empty());
    REQUIRE(f.events.canceled.size() == 1);
    CHECK(f.events.canceled[0].reason == CancelReason::InsufficientFunds);
}

TEST(market_sell_remainder_is_released) {
    Fixture f;
    const AccountId b = f.trader(0, 300), s = f.trader(10, 0);
    f.engine.submit_limit(b, Buy, 100, 3);
    f.engine.submit_market(s, Sell, 10);
    CHECK_EQ(f.base(s).available, Amount{7});
    CHECK_EQ(f.base(s).reserved, Amount{0});
    CHECK_EQ(f.quote(s).available, Amount{300});
    CHECK_EQ(f.base(b).available, Amount{3});
    CHECK(f.valid());
}

TEST(self_trade_prevention_releases_canceled_reservation) {
    Fixture f;
    const AccountId a = f.trader(10, 1'000);
    f.engine.submit_limit(a, Sell, 100, 10);
    CHECK_EQ(f.base(a).reserved, Amount{10});
    f.engine.submit_limit(a, Buy, 100, 5);  // would self-trade: resting sell is canceled
    CHECK_EQ(f.base(a).reserved, Amount{0});
    CHECK_EQ(f.base(a).available, Amount{10});
    CHECK_EQ(f.quote(a).reserved, Amount{500});  // the buy rests
    CHECK(f.valid());
}

TEST(withdraw_cannot_touch_reserved_funds) {
    Fixture f;
    const AccountId a = f.trader(10, 0);
    f.engine.submit_limit(a, Sell, 100, 8);
    CHECK(!f.engine.withdraw(a, Asset::Base, 3));
    CHECK(f.engine.withdraw(a, Asset::Base, 2));
    CHECK_EQ(f.base(a).available, Amount{0});
    CHECK_EQ(f.engine.total_supply(Asset::Base), Amount{8});
    CHECK(f.valid());
}

TEST(deposit_validation_and_supply_cap) {
    Fixture f;
    const AccountId a = f.engine.create_account();
    CHECK(!f.engine.deposit(a, Asset::Quote, 0));
    CHECK(!f.engine.deposit(a, Asset::Quote, -10));
    CHECK(!f.engine.deposit(a + 1, Asset::Quote, 10));
    CHECK(f.engine.deposit(a, Asset::Quote, std::numeric_limits<Amount>::max() - 5));
    CHECK(!f.engine.deposit(a, Asset::Quote, 6));  // would overflow total supply
    CHECK(f.engine.deposit(a, Asset::Quote, 5));
    CHECK(f.valid());
}

TEST(largest_order_notional_does_not_overflow) {
    Fixture f;
    const Amount max_notional = kMaxPrice * kMaxQty;  // 1e18
    const AccountId b = f.trader(0, max_notional), s = f.trader(kMaxQty, 0);
    f.engine.submit_limit(s, Sell, kMaxPrice, kMaxQty);
    f.engine.submit_limit(b, Buy, kMaxPrice, kMaxQty);
    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.quote(s).available, max_notional);
    CHECK_EQ(f.base(b).available, Amount{kMaxQty});
    CHECK(f.valid());
}

TEST(supply_is_conserved_across_many_trades) {
    Fixture f;
    const AccountId a = f.trader(), b = f.trader(), c = f.trader();
    const Amount base0 = f.engine.total_supply(Asset::Base);
    const Amount quote0 = f.engine.total_supply(Asset::Quote);
    for (int i = 0; i < 50; ++i) {
        f.engine.submit_limit(a, Sell, 100 + i % 5, 3);
        f.engine.submit_limit(b, Buy, 98 + i % 7, 4);
        f.engine.submit_market(c, i % 2 ? Buy : Sell, 2);
        CHECK(f.valid());
    }
    Amount base = 0, quote = 0;
    for (AccountId id : {a, b, c}) {
        base += f.base(id).total();
        quote += f.quote(id).total();
    }
    CHECK_EQ(base, base0);
    CHECK_EQ(quote, quote0);
    CHECK(!f.events.trades.empty());
}
