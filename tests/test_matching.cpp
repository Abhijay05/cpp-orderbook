// Matching semantics: price-time priority, partial fills, order types,
// cancellation, self-trade prevention and the order lifecycle events.

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace ob;
using testing::Fixture;

namespace {
constexpr Side Buy = Side::Buy;
constexpr Side Sell = Side::Sell;
}  // namespace

TEST(resting_orders_set_best_prices_and_depth) {
    Fixture f;
    const AccountId a = f.trader();
    f.engine.submit_limit(a, Buy, 100, 10);
    f.engine.submit_limit(a, Buy, 99, 5);
    f.engine.submit_limit(a, Buy, 100, 4);
    f.engine.submit_limit(a, Sell, 105, 7);
    f.engine.submit_limit(a, Sell, 103, 3);

    CHECK(f.events.trades.empty());
    CHECK_EQ(*f.engine.book().best_price(Buy), Price{100});
    CHECK_EQ(*f.engine.book().best_price(Sell), Price{103});

    const auto bids = f.engine.book().depth(Buy, 10);
    REQUIRE(bids.size() == 2);
    CHECK_EQ(bids[0].price, Price{100});
    CHECK_EQ(bids[0].quantity, Qty{14});
    CHECK_EQ(bids[0].orders, 2u);
    CHECK_EQ(bids[1].price, Price{99});

    const auto asks = f.engine.book().depth(Sell, 1);
    REQUIRE(asks.size() == 1);  // max_levels respected
    CHECK_EQ(asks[0].price, Price{103});
    CHECK_EQ(f.engine.book().order_count(), std::size_t{5});
    CHECK(f.valid());
}

TEST(order_ids_are_sequential_and_returned) {
    Fixture f;
    const AccountId a = f.trader();
    CHECK_EQ(f.engine.submit_limit(a, Buy, 100, 1), OrderId{1});
    CHECK_EQ(f.engine.submit_limit(a, Buy, 100, 1), OrderId{2});
    CHECK_EQ(f.engine.submit_market(a, Sell, 1), OrderId{3});
}

TEST(fifo_within_a_price_level) {
    Fixture f;
    const AccountId s1 = f.trader(), s2 = f.trader(), b = f.trader();
    const OrderId first = f.engine.submit_limit(s1, Sell, 100, 5);
    const OrderId second = f.engine.submit_limit(s2, Sell, 100, 5);
    f.engine.submit_limit(b, Buy, 100, 7);

    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[0].maker_order_id, first);
    CHECK_EQ(f.events.trades[0].quantity, Qty{5});
    CHECK_EQ(f.events.trades[1].maker_order_id, second);
    CHECK_EQ(f.events.trades[1].quantity, Qty{2});
    CHECK_EQ(f.engine.book().find(second)->remaining, Qty{3});
    CHECK(f.engine.book().find(first) == nullptr);
    CHECK(f.valid());
}

TEST(better_price_beats_earlier_time) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    const OrderId worse = f.engine.submit_limit(s, Sell, 101, 3);
    const OrderId better = f.engine.submit_limit(s, Sell, 100, 3);
    f.engine.submit_limit(b, Buy, 101, 4);

    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[0].maker_order_id, better);
    CHECK_EQ(f.events.trades[0].price, Price{100});  // trades at the maker's price
    CHECK_EQ(f.events.trades[1].maker_order_id, worse);
    CHECK_EQ(f.events.trades[1].price, Price{101});
    CHECK_EQ(f.events.trades[1].quantity, Qty{1});
}

TEST(incoming_remainder_rests_after_partial_fill) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 5);
    const OrderId buy = f.engine.submit_limit(b, Buy, 100, 8);

    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].taker_remaining, Qty{3});
    CHECK(!f.engine.book().best_price(Sell).has_value());
    CHECK_EQ(*f.engine.book().best_price(Buy), Price{100});
    CHECK_EQ(f.engine.book().find(buy)->remaining, Qty{3});
    CHECK(f.events.filled.size() == 1);  // only the maker
    CHECK(f.valid());
}

TEST(resting_order_partially_filled_keeps_its_place) {
    Fixture f;
    const AccountId s1 = f.trader(), s2 = f.trader(), b = f.trader();
    const OrderId first = f.engine.submit_limit(s1, Sell, 100, 10);
    f.engine.submit_limit(s2, Sell, 100, 10);
    f.engine.submit_limit(b, Buy, 100, 4);
    f.engine.submit_limit(b, Buy, 100, 4);

    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[1].maker_order_id, first);  // still at the front
    CHECK_EQ(f.events.trades[1].maker_remaining, Qty{2});
    CHECK_EQ(f.engine.book().depth(Sell, 1)[0].quantity, Qty{12});
}

TEST(aggressive_limit_sweeps_levels_then_rests) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 2);
    f.engine.submit_limit(s, Sell, 101, 2);
    f.engine.submit_limit(s, Sell, 102, 2);
    f.engine.submit_limit(b, Buy, 101, 5);

    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[0].price, Price{100});
    CHECK_EQ(f.events.trades[1].price, Price{101});
    CHECK_EQ(*f.engine.book().best_price(Buy), Price{101});
    CHECK_EQ(f.engine.book().depth(Buy, 1)[0].quantity, Qty{1});
    CHECK_EQ(*f.engine.book().best_price(Sell), Price{102});
    CHECK_EQ(f.engine.book().level_count(Sell), std::size_t{1});
    CHECK(f.valid());
}

TEST(non_crossing_orders_do_not_trade) {
    Fixture f;
    const AccountId a = f.trader(), b = f.trader();
    f.engine.submit_limit(a, Buy, 99, 5);
    f.engine.submit_limit(b, Sell, 100, 5);
    CHECK(f.events.trades.empty());
    CHECK_EQ(f.engine.book().order_count(), std::size_t{2});
}

TEST(sell_taker_hits_highest_bid_first) {
    Fixture f;
    const AccountId b = f.trader(), s = f.trader();
    f.engine.submit_limit(b, Buy, 98, 1);
    const OrderId top = f.engine.submit_limit(b, Buy, 99, 1);
    f.engine.submit_limit(s, Sell, 97, 1);
    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].maker_order_id, top);
    CHECK_EQ(f.events.trades[0].price, Price{99});
    CHECK_EQ(f.events.trades[0].buyer, b);
    CHECK_EQ(f.events.trades[0].seller, s);
    CHECK_EQ(f.events.trades[0].taker_side, Sell);
}

TEST(market_order_sweeps_and_cancels_remainder) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 2);
    f.engine.submit_limit(s, Sell, 101, 3);
    const OrderId m = f.engine.submit_market(b, Buy, 10);

    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[1].price, Price{101});
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].order_id, m);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{5});
    CHECK(f.events.canceled[0].reason == CancelReason::Unfilled);
    CHECK_EQ(f.engine.book().order_count(), std::size_t{0});  // market orders never rest
    CHECK(f.valid());
}

TEST(market_order_on_empty_book_is_canceled) {
    Fixture f;
    const AccountId a = f.trader();
    f.engine.submit_market(a, Sell, 5);
    CHECK_EQ(f.events.accepted.size(), std::size_t{1});
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{5});
    CHECK(f.valid());
}

TEST(market_order_fully_filled_reports_filled) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 5);
    const OrderId m = f.engine.submit_market(b, Buy, 5);
    REQUIRE(f.events.filled.size() == 2);
    CHECK_EQ(f.events.filled[0].order_id, OrderId{1});  // maker first
    CHECK_EQ(f.events.filled[1].order_id, m);
    CHECK(f.events.canceled.empty());
}

TEST(ioc_limit_fills_what_it_can_and_never_rests) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 2);
    f.engine.submit_limit(s, Sell, 102, 5);
    const OrderId ioc = f.engine.submit_limit(b, Buy, 101, 5, TimeInForce::IOC);

    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].quantity, Qty{2});
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].order_id, ioc);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{3});
    CHECK(!f.engine.book().best_price(Buy).has_value());
    CHECK_EQ(*f.engine.book().best_price(Sell), Price{102});
    CHECK(f.valid());
}

TEST(cancel_removes_resting_order) {
    Fixture f;
    const AccountId a = f.trader();
    const OrderId id = f.engine.submit_limit(a, Buy, 100, 10);
    CHECK(f.engine.cancel(a, id));
    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].canceled_quantity, Qty{10});
    CHECK(f.events.canceled[0].reason == CancelReason::UserRequested);
    CHECK_EQ(f.engine.book().order_count(), std::size_t{0});
    CHECK_EQ(f.engine.book().level_count(Buy), std::size_t{0});

    CHECK(!f.engine.cancel(a, id));  // second cancel: already gone
    REQUIRE(f.events.rejected.size() == 1);
    CHECK(f.events.rejected[0].request == RequestKind::Cancel);
    CHECK(f.events.rejected[0].reason == RejectReason::UnknownOrder);
    CHECK(f.valid());
}

TEST(cancel_from_middle_of_queue_preserves_fifo) {
    Fixture f;
    const AccountId a = f.trader(), b = f.trader(), c = f.trader(), d = f.trader();
    const OrderId o1 = f.engine.submit_limit(a, Sell, 100, 1);
    const OrderId o2 = f.engine.submit_limit(b, Sell, 100, 1);
    const OrderId o3 = f.engine.submit_limit(c, Sell, 100, 1);
    CHECK(f.engine.cancel(b, o2));
    CHECK(f.valid());
    f.engine.submit_limit(d, Buy, 100, 2);
    REQUIRE(f.events.trades.size() == 2);
    CHECK_EQ(f.events.trades[0].maker_order_id, o1);
    CHECK_EQ(f.events.trades[1].maker_order_id, o3);
}

TEST(cancel_head_and_tail_of_queue) {
    Fixture f;
    const AccountId a = f.trader();
    const OrderId o1 = f.engine.submit_limit(a, Buy, 100, 1);
    const OrderId o2 = f.engine.submit_limit(a, Buy, 100, 2);
    const OrderId o3 = f.engine.submit_limit(a, Buy, 100, 3);
    CHECK(f.engine.cancel(a, o1));
    CHECK(f.engine.cancel(a, o3));
    CHECK(f.valid());
    const auto bids = f.engine.book().depth(Buy, 5);
    REQUIRE(bids.size() == 1);
    CHECK_EQ(bids[0].quantity, Qty{2});
    CHECK_EQ(bids[0].orders, 1u);
    CHECK(f.engine.cancel(a, o2));
    CHECK_EQ(f.engine.book().level_count(Buy), std::size_t{0});
}

TEST(cancel_by_non_owner_is_rejected) {
    Fixture f;
    const AccountId a = f.trader(), mallory = f.trader();
    const OrderId id = f.engine.submit_limit(a, Buy, 100, 10);
    CHECK(!f.engine.cancel(mallory, id));
    REQUIRE(f.events.rejected.size() == 1);
    CHECK(f.events.rejected[0].reason == RejectReason::NotOrderOwner);
    CHECK(f.engine.book().find(id) != nullptr);
}

TEST(cancel_after_full_fill_is_unknown_order) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    const OrderId id = f.engine.submit_limit(s, Sell, 100, 5);
    f.engine.submit_limit(b, Buy, 100, 5);
    CHECK(!f.engine.cancel(s, id));
    REQUIRE(f.events.rejected.size() == 1);
    CHECK(f.events.rejected[0].reason == RejectReason::UnknownOrder);
}

TEST(invalid_requests_are_rejected_without_consuming_ids) {
    Fixture f;
    const AccountId a = f.trader();
    CHECK_EQ(f.engine.submit_limit(a, Buy, 0, 1), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(a, Buy, -5, 1), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(a, Buy, kMaxPrice + 1, 1), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(a, Buy, 100, 0), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(a, Sell, 100, -1), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(a, Sell, 100, kMaxQty + 1), kNoOrderId);
    CHECK_EQ(f.engine.submit_market(a, Buy, 0), kNoOrderId);
    CHECK_EQ(f.engine.submit_limit(99, Buy, 100, 1), kNoOrderId);
    CHECK_EQ(f.engine.submit_market(99, Buy, 1), kNoOrderId);
    CHECK(!f.engine.cancel(99, 1));

    REQUIRE(f.events.rejected.size() == 10);
    CHECK(f.events.rejected[0].reason == RejectReason::InvalidPrice);
    CHECK(f.events.rejected[2].reason == RejectReason::InvalidPrice);
    CHECK(f.events.rejected[3].reason == RejectReason::InvalidQuantity);
    CHECK(f.events.rejected[5].reason == RejectReason::InvalidQuantity);
    CHECK(f.events.rejected[6].reason == RejectReason::InvalidQuantity);
    CHECK(f.events.rejected[7].reason == RejectReason::UnknownAccount);
    CHECK(f.events.rejected[9].reason == RejectReason::UnknownAccount);
    CHECK(f.events.accepted.empty());
    CHECK_EQ(f.engine.submit_limit(a, Buy, 100, 1), OrderId{1});
}

TEST(self_trade_prevention_cancels_resting_order) {
    Fixture f;
    const AccountId a = f.trader(), b = f.trader();
    const OrderId own = f.engine.submit_limit(a, Sell, 100, 5);
    const OrderId other = f.engine.submit_limit(b, Sell, 100, 5);
    f.engine.submit_limit(a, Buy, 100, 5);

    REQUIRE(f.events.canceled.size() == 1);
    CHECK_EQ(f.events.canceled[0].order_id, own);
    CHECK(f.events.canceled[0].reason == CancelReason::SelfTradePrevention);
    REQUIRE(f.events.trades.size() == 1);
    CHECK_EQ(f.events.trades[0].maker_order_id, other);
    CHECK_EQ(f.events.trades[0].buyer, a);
    CHECK_EQ(f.events.trades[0].seller, b);
    CHECK_EQ(f.engine.book().order_count(), std::size_t{0});
    CHECK(f.valid());
}

TEST(full_lifecycle_event_sequence) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    f.engine.submit_limit(s, Sell, 100, 3);
    f.engine.submit_limit(b, Buy, 100, 5);
    f.engine.cancel(b, 2);

    const std::vector<std::string> expected = {
        "ACCEPTED  order=1 acct=0 SELL LIMIT GTC px=100 qty=3",
        "ACCEPTED  order=2 acct=1 BUY LIMIT GTC px=100 qty=5",
        "TRADE     #1 3 @ 100 taker=2(BUY) maker=1 buyer=1 seller=0 taker_left=2 maker_left=0",
        "FILLED    order=1 acct=0",
        "CANCELED  order=2 acct=1 qty=2 reason=UserRequested",
    };
    REQUIRE(f.events.log.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) CHECK_EQ(f.events.log[i], expected[i]);
}

TEST(book_empties_cleanly_and_reuses_levels) {
    Fixture f;
    const AccountId s = f.trader(), b = f.trader();
    for (int round = 0; round < 3; ++round) {
        for (Price p = 100; p < 110; ++p) f.engine.submit_limit(s, Sell, p, 2);
        f.engine.submit_market(b, Buy, 20);
        CHECK_EQ(f.engine.book().order_count(), std::size_t{0});
        CHECK_EQ(f.engine.book().level_count(Sell), std::size_t{0});
        CHECK(f.valid());
    }
    CHECK_EQ(f.events.trades.size(), std::size_t{30});
}
