#pragma once

#include "order.hpp"

#include <cstddef>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace uncross {

struct RiskLimits {
    std::optional<Quantity> max_quantity{};
    std::optional<std::uint64_t> price_collar_ticks{};
};

enum class RejectReason {
    DuplicateId,
    MaxQuantityExceeded,
    PriceCollarExceeded,
    InsufficientLiquidity,
    AuctionLimitOnly,
};

struct AuctionResult {
    std::optional<PriceTicks> clearing_price;
    std::vector<Trade> trades;
    std::vector<Order> cancelled_makers;
};

struct MatchResult {
    // Contiguous fills preserve execution order at the cost of storage per trade.
    std::vector<Trade> trades;
    Quantity resting_quantity{};
    Quantity cancelled_quantity{};
    // Keep the remaining quantity of each self-trade cancellation separate from the taker's.
    std::vector<Order> cancelled_makers;
};

class SubmitResult {
public:
    SubmitResult(MatchResult match) : outcome_(std::move(match)) {}
    SubmitResult(RejectReason reason) : outcome_(reason) {}

    [[nodiscard]] explicit operator bool() const noexcept {
        return std::holds_alternative<MatchResult>(outcome_);
    }
    [[nodiscard]] const MatchResult& value() const { return std::get<MatchResult>(outcome_); }
    [[nodiscard]] const MatchResult* operator->() const { return &value(); }
    [[nodiscard]] RejectReason error() const { return std::get<RejectReason>(outcome_); }

private:
    // A tagged result prevents rejected orders from exposing provisional trades.
    std::variant<MatchResult, RejectReason> outcome_;
};

class OrderBook {
public:
    // A list gives FIFO insertion and stable O(1) erasure at the cost of a node per order.
    using OrderQueue = std::list<Order>;
    // Sorted levels give O(1) access to either extreme and O(log levels) insertion.
    using PriceLevels = std::map<PriceTicks, OrderQueue>;

    // Copy the sorted levels and FIFO queues for exact comparisons, never the iterator index.
    struct Snapshot {
        PriceLevels bids;
        PriceLevels asks;
        std::optional<PriceTicks> last_trade_price;
        bool preopen{};

        bool operator==(const Snapshot&) const = default;
    };

    OrderBook() = default;
    explicit OrderBook(RiskLimits limits) : limits_(limits) {}
    // Moving the containers transfers their nodes without invalidating order locations.
    OrderBook(OrderBook&&) = default;
    // Copying the index would leave its iterators pointing into the original book.
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    void begin_auction();
    [[nodiscard]] bool in_preopen() const noexcept { return preopen_; }
    [[nodiscard]] AuctionResult uncross(std::optional<PriceTicks> reference = std::nullopt);

    [[nodiscard]] SubmitResult submit_limit(const Order& order);
    [[nodiscard]] SubmitResult submit_market(OrderId id, Side side, Quantity quantity,
                                            std::optional<TraderId> trader_id = std::nullopt);
    [[nodiscard]] SubmitResult submit_ioc(const Order& order);
    [[nodiscard]] SubmitResult submit_fok(const Order& order);

    // Raw book operations: add bypasses risk and matching. Both return false on an ID error.
    [[nodiscard]] bool add(const Order& order);
    [[nodiscard]] bool cancel(OrderId id);

    [[nodiscard]] std::size_t size() const noexcept { return by_id_.size(); }
    [[nodiscard]] Snapshot snapshot() const { return {bids_, asks_, last_trade_price_, preopen_}; }
    [[nodiscard]] std::optional<PriceTicks> last_trade_price() const noexcept {
        return last_trade_price_;
    }
    // Both maps are ascending: the highest bid is last and the lowest ask is first.
    [[nodiscard]] const PriceLevels& bids() const noexcept { return bids_; }
    [[nodiscard]] const PriceLevels& asks() const noexcept { return asks_; }

private:
    static std::uint64_t tick_distance(PriceTicks a, PriceTicks b);
    SubmitResult match(const Order& order, OrderType type);

    struct Location {
        PriceLevels::iterator level;
        OrderQueue::iterator order;
        // FIFO alone cannot identify the older order across opposite sides.
        std::uint64_t arrival;
    };

    RiskLimits limits_;
    std::optional<PriceTicks> last_trade_price_;
    bool preopen_{};
    std::uint64_t next_arrival_{};
    PriceLevels bids_;
    PriceLevels asks_;
    // One extra entry per order buys average O(1) cancellation, even for the last at a price.
    std::unordered_map<OrderId, Location> by_id_;
};

}  // namespace uncross
