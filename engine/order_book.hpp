#pragma once

#include "order.hpp"

#include <cstddef>
#include <list>
#include <map>
#include <unordered_map>

namespace uncross {

class OrderBook {
public:
    // A list gives FIFO insertion and stable O(1) erasure at the cost of a node per order.
    using OrderQueue = std::list<Order>;
    // Sorted levels give O(1) access to either extreme and O(log levels) insertion.
    using PriceLevels = std::map<PriceTicks, OrderQueue>;

    OrderBook() = default;
    // Copying the index would leave its iterators pointing into the original book.
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // False means the ID is already resting (add) or not resting (cancel).
    [[nodiscard]] bool add(const Order& order);
    [[nodiscard]] bool cancel(OrderId id);

    [[nodiscard]] std::size_t size() const noexcept { return by_id_.size(); }
    // Both maps are ascending: the highest bid is last and the lowest ask is first.
    [[nodiscard]] const PriceLevels& bids() const noexcept { return bids_; }
    [[nodiscard]] const PriceLevels& asks() const noexcept { return asks_; }

private:
    struct Location {
        PriceLevels::iterator level;
        OrderQueue::iterator order;
    };

    PriceLevels bids_;
    PriceLevels asks_;
    // One extra entry per order buys average O(1) cancellation, even for the last at a price.
    std::unordered_map<OrderId, Location> by_id_;
};

}  // namespace uncross
