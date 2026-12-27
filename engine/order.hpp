#pragma once

#include <cstdint>

namespace uncross {

using OrderId = std::uint64_t;
using PriceTicks = std::int64_t;
using Quantity = std::uint64_t;

enum class Side { Buy, Sell };

struct Order {
    OrderId id;
    Side side;
    PriceTicks price_ticks;
    Quantity quantity;

    bool operator==(const Order&) const = default;
};

struct Trade {
    OrderId maker_id;
    OrderId taker_id;
    PriceTicks price_ticks;
    Quantity quantity;

    bool operator==(const Trade&) const = default;
};

}  // namespace uncross
