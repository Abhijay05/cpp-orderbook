#include "ob/format.hpp"

#include <sstream>

namespace ob {

std::string describe(const OrderAccepted& e) {
    std::ostringstream os;
    os << "ACCEPTED  order=" << e.order_id << " acct=" << e.account << ' ' << to_string(e.side)
       << ' ' << to_string(e.type);
    if (e.type == OrderType::Limit) {
        os << ' ' << to_string(e.tif) << " px=" << e.price;
    }
    os << " qty=" << e.quantity;
    return os.str();
}

std::string describe(const OrderRejected& e) {
    std::ostringstream os;
    os << "REJECTED  ";
    if (e.request == RequestKind::Cancel) {
        os << "cancel order=" << e.order_id;
    } else {
        os << "new-order";
    }
    os << " acct=" << e.account << " reason=" << to_string(e.reason);
    return os.str();
}

std::string describe(const Trade& e) {
    std::ostringstream os;
    os << "TRADE     #" << e.trade_id << ' ' << e.quantity << " @ " << e.price
       << " taker=" << e.taker_order_id << '(' << to_string(e.taker_side) << ')'
       << " maker=" << e.maker_order_id << " buyer=" << e.buyer << " seller=" << e.seller
       << " taker_left=" << e.taker_remaining << " maker_left=" << e.maker_remaining;
    return os.str();
}

std::string describe(const OrderCanceled& e) {
    std::ostringstream os;
    os << "CANCELED  order=" << e.order_id << " acct=" << e.account
       << " qty=" << e.canceled_quantity << " reason=" << to_string(e.reason);
    return os.str();
}

std::string describe(const OrderFilled& e) {
    std::ostringstream os;
    os << "FILLED    order=" << e.order_id << " acct=" << e.account;
    return os.str();
}

}  // namespace ob
