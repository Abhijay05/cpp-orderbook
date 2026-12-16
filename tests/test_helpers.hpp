#pragma once

#include <string>
#include <vector>

#include "ob/format.hpp"
#include "ob/matching_engine.hpp"

namespace testing {

// Records every event, both typed (for precise assertions) and as text (for
// comparing whole event streams).
struct RecordingListener : ob::EventListener {
    std::vector<ob::OrderAccepted> accepted;
    std::vector<ob::OrderRejected> rejected;
    std::vector<ob::Trade> trades;
    std::vector<ob::OrderCanceled> canceled;
    std::vector<ob::OrderFilled> filled;
    std::vector<std::string> log;

    void on_accepted(const ob::OrderAccepted& e) override {
        accepted.push_back(e);
        log.push_back(ob::describe(e));
    }
    void on_rejected(const ob::OrderRejected& e) override {
        rejected.push_back(e);
        log.push_back(ob::describe(e));
    }
    void on_trade(const ob::Trade& e) override {
        trades.push_back(e);
        log.push_back(ob::describe(e));
    }
    void on_canceled(const ob::OrderCanceled& e) override {
        canceled.push_back(e);
        log.push_back(ob::describe(e));
    }
    void on_filled(const ob::OrderFilled& e) override {
        filled.push_back(e);
        log.push_back(ob::describe(e));
    }

    void clear() {
        accepted.clear();
        rejected.clear();
        trades.clear();
        canceled.clear();
        filled.clear();
        log.clear();
    }
};

struct Fixture {
    RecordingListener events;
    ob::MatchingEngine engine{&events};

    // An account with plenty of both assets unless told otherwise.
    ob::AccountId trader(ob::Amount base = 1'000'000, ob::Amount quote = 1'000'000'000) {
        const ob::AccountId id = engine.create_account();
        if (base > 0) engine.deposit(id, ob::Asset::Base, base);
        if (quote > 0) engine.deposit(id, ob::Asset::Quote, quote);
        return id;
    }

    const ob::Balance& base(ob::AccountId id) const { return engine.account(id)->base; }
    const ob::Balance& quote(ob::AccountId id) const { return engine.account(id)->quote; }

    bool valid() const { return !engine.validate().has_value(); }
};

}  // namespace testing
