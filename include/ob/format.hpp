#pragma once

#include <string>

#include "ob/events.hpp"

namespace ob {

// Human-readable, stable one-line renderings of events. Used by the replay
// tool and by tests that compare event streams.
std::string describe(const OrderAccepted& e);
std::string describe(const OrderRejected& e);
std::string describe(const Trade& e);
std::string describe(const OrderCanceled& e);
std::string describe(const OrderFilled& e);

}  // namespace ob
