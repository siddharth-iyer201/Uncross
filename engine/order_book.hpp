#pragma once

#include "order.hpp"

#include <cstddef>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace uncross {

struct MatchResult {
    // Contiguous fills preserve execution order at the cost of storage per trade.
    std::vector<Trade> trades;
    Quantity resting_quantity{};
    Quantity cancelled_quantity{};
};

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

    // Submit against the opposite side. A duplicate resting ID returns nullopt.
    [[nodiscard]] std::optional<MatchResult> submit_limit(const Order& order);
    [[nodiscard]] std::optional<MatchResult> submit_market(OrderId id, Side side, Quantity quantity);

    // Raw book operations: add rests without matching. Both return false on an ID error.
    [[nodiscard]] bool add(const Order& order);
    [[nodiscard]] bool cancel(OrderId id);

    [[nodiscard]] std::size_t size() const noexcept { return by_id_.size(); }
    // Both maps are ascending: the highest bid is last and the lowest ask is first.
    [[nodiscard]] const PriceLevels& bids() const noexcept { return bids_; }
    [[nodiscard]] const PriceLevels& asks() const noexcept { return asks_; }

private:
    std::optional<MatchResult> match(OrderId id, Side side, Quantity remaining,
                                     std::optional<PriceTicks> limit);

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
