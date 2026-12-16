// replay: drive the matching engine from a text script (file or stdin) and
// print every event. Handy for demos and for reproducing a scenario by hand.
//
//   account                         create an account (ids start at 0)
//   deposit  <acct> base|quote <n>
//   withdraw <acct> base|quote <n>
//   limit    <acct> buy|sell <price> <qty> [ioc]
//   market   <acct> buy|sell <qty>
//   cancel   <acct> <order-id>
//   book     [levels]               print the top of the book (default 5)
//   balance  <acct>
//   check                           run the full invariant check
//   # ...                           comment
//
// Usage: replay [script]        (reads stdin when no script is given)

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "ob/format.hpp"
#include "ob/matching_engine.hpp"

using namespace ob;

namespace {

struct Printer : EventListener {
    void on_accepted(const OrderAccepted& e) override { print(describe(e)); }
    void on_rejected(const OrderRejected& e) override { print(describe(e)); }
    void on_trade(const Trade& e) override { print(describe(e)); }
    void on_canceled(const OrderCanceled& e) override { print(describe(e)); }
    void on_filled(const OrderFilled& e) override { print(describe(e)); }
    static void print(const std::string& s) { std::printf("    %s\n", s.c_str()); }
};

bool parse_side(const std::string& s, Side& out) {
    if (s == "buy") out = Side::Buy;
    else if (s == "sell") out = Side::Sell;
    else return false;
    return true;
}

bool parse_asset(const std::string& s, Asset& out) {
    if (s == "base") out = Asset::Base;
    else if (s == "quote") out = Asset::Quote;
    else return false;
    return true;
}

void print_book(const MatchingEngine& engine, std::size_t levels) {
    auto asks = engine.book().depth(Side::Sell, levels);
    const auto bids = engine.book().depth(Side::Buy, levels);
    std::reverse(asks.begin(), asks.end());  // highest ask on top
    std::printf("    %-6s %10s %10s %7s\n", "", "price", "qty", "orders");
    for (const auto& l : asks) {
        std::printf("    %-6s %10lld %10lld %7u\n", "ASK", static_cast<long long>(l.price),
                    static_cast<long long>(l.quantity), l.orders);
    }
    const auto bb = engine.book().best_price(Side::Buy);
    const auto ba = engine.book().best_price(Side::Sell);
    if (bb && ba) {
        std::printf("    ------ spread %lld ------\n", static_cast<long long>(*ba - *bb));
    } else {
        std::printf("    ------------------------\n");
    }
    for (const auto& l : bids) {
        std::printf("    %-6s %10lld %10lld %7u\n", "BID", static_cast<long long>(l.price),
                    static_cast<long long>(l.quantity), l.orders);
    }
}

void print_balance(const MatchingEngine& engine, AccountId id) {
    const Account* a = engine.account(id);
    if (a == nullptr) {
        std::printf("    no such account\n");
        return;
    }
    std::printf("    acct %u  base  available=%lld reserved=%lld\n", id,
                static_cast<long long>(a->base.available), static_cast<long long>(a->base.reserved));
    std::printf("    acct %u  quote available=%lld reserved=%lld\n", id,
                static_cast<long long>(a->quote.available),
                static_cast<long long>(a->quote.reserved));
}

}  // namespace

int main(int argc, char** argv) {
    std::ifstream file;
    if (argc > 1) {
        file.open(argv[1]);
        if (!file) {
            std::fprintf(stderr, "cannot open %s\n", argv[1]);
            return 2;
        }
    }
    std::istream& in = argc > 1 ? static_cast<std::istream&>(file) : std::cin;

    Printer printer;
    MatchingEngine engine(&printer);
    std::string line;
    int line_no = 0;
    int errors = 0;

    while (std::getline(in, line)) {
        ++line_no;
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        if (line[first] == '#') {
            std::printf("%s\n", line.c_str() + first);
            continue;
        }
        std::istringstream ss(line);
        std::string cmd;
        ss >> cmd;
        std::printf("> %s\n", line.c_str() + first);

        bool ok = true;
        if (cmd == "account") {
            std::printf("    account %u created\n", engine.create_account());
        } else if (cmd == "deposit" || cmd == "withdraw") {
            AccountId acct = 0;
            std::string asset_s;
            Amount amount = 0;
            Asset asset = Asset::Base;
            ok = static_cast<bool>(ss >> acct >> asset_s >> amount) && parse_asset(asset_s, asset);
            if (ok) {
                const bool done = cmd == "deposit" ? engine.deposit(acct, asset, amount)
                                                   : engine.withdraw(acct, asset, amount);
                std::printf("    %s %s\n", cmd.c_str(), done ? "ok" : "REFUSED");
            }
        } else if (cmd == "limit") {
            AccountId acct = 0;
            std::string side_s, tif_s;
            Price px = 0;
            Qty qty = 0;
            Side side = Side::Buy;
            ok = static_cast<bool>(ss >> acct >> side_s >> px >> qty) && parse_side(side_s, side);
            ss >> tif_s;
            if (ok) {
                engine.submit_limit(acct, side, px, qty,
                                    tif_s == "ioc" ? TimeInForce::IOC : TimeInForce::GTC);
            }
        } else if (cmd == "market") {
            AccountId acct = 0;
            std::string side_s;
            Qty qty = 0;
            Side side = Side::Buy;
            ok = static_cast<bool>(ss >> acct >> side_s >> qty) && parse_side(side_s, side);
            if (ok) engine.submit_market(acct, side, qty);
        } else if (cmd == "cancel") {
            AccountId acct = 0;
            OrderId id = 0;
            ok = static_cast<bool>(ss >> acct >> id);
            if (ok) engine.cancel(acct, id);
        } else if (cmd == "book") {
            std::size_t levels = 5;
            ss >> levels;
            print_book(engine, levels);
        } else if (cmd == "balance") {
            AccountId acct = 0;
            ok = static_cast<bool>(ss >> acct);
            if (ok) print_balance(engine, acct);
        } else if (cmd == "check") {
            const auto err = engine.validate();
            std::printf("    invariants: %s\n", err ? err->c_str() : "OK");
            if (err) ++errors;
        } else {
            ok = false;
        }
        if (!ok) {
            std::fprintf(stderr, "line %d: cannot parse: %s\n", line_no, line.c_str());
            ++errors;
        }
    }
    return errors == 0 ? 0 : 1;
}
