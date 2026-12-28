#include "order_book.hpp"

#include <algorithm>
#include <ranges>

namespace uncross {

std::uint64_t OrderBook::tick_distance(PriceTicks a, PriceTicks b) {
    // Subtract unsigned values so even INT64_MAX - INT64_MIN fits.
    const auto [low, high] = std::minmax(a, b);
    return static_cast<std::uint64_t>(high) - static_cast<std::uint64_t>(low);
}

SubmitResult OrderBook::submit_limit(const Order& order) {
    return match(order, OrderType::Limit);
}

SubmitResult OrderBook::submit_market(OrderId id, Side side, Quantity quantity,
                                      std::optional<TraderId> trader_id) {
    return match({id, side, 0, quantity, trader_id}, OrderType::Market);
}

SubmitResult OrderBook::submit_ioc(const Order& order) {
    return match(order, OrderType::IOC);
}

SubmitResult OrderBook::submit_fok(const Order& order) {
    return match(order, OrderType::FOK);
}

SubmitResult OrderBook::match(const Order& order, OrderType type) {
    if (preopen_ && type != OrderType::Limit) {
        return RejectReason::AuctionLimitOnly;
    }
    if (by_id_.contains(order.id)) {
        return RejectReason::DuplicateId;
    }
    if (limits_.max_quantity && order.quantity > *limits_.max_quantity) {
        return RejectReason::MaxQuantityExceeded;
    }
    const bool priced = type != OrderType::Market;
    if (priced && limits_.price_collar_ticks && last_trade_price_ &&
        tick_distance(order.price_ticks, *last_trade_price_) > *limits_.price_collar_ticks) {
        return RejectReason::PriceCollarExceeded;
    }

    // Stage both fills and maker cancellations. A failed FOK discards the entire plan.
    MatchResult result;
    Quantity remaining = order.quantity;
    const bool buying = order.side == Side::Buy;
    const auto collect = [&](const auto& levels) {
        for (const auto& [price, queue] : levels) {
            if (priced && (buying ? price > order.price_ticks : price < order.price_ticks)) {
                break;
            }
            for (const auto& maker : queue) {
                if (remaining == 0) {
                    return;
                }
                if (order.trader_id && order.trader_id == maker.trader_id) {
                    result.cancelled_makers.push_back(maker);
                    continue;
                }
                const auto quantity = std::min(remaining, maker.quantity);
                result.trades.push_back({maker.id, order.id, price, quantity});
                remaining -= quantity;
            }
        }
    };

    // Pre-open limits use the same risk checks and FIFO insertion, but never match here.
    if (!preopen_) {
        if (buying) {
            collect(asks_);
        } else {
            collect(std::views::reverse(bids_));
        }
    }

    if (type == OrderType::FOK && remaining > 0) {
        return RejectReason::InsufficientLiquidity;
    }

    // Allocate any resting remainder before committing changes to existing orders.
    if (type == OrderType::Limit && remaining > 0) {
        auto resting = order;
        resting.quantity = remaining;
        if (!add(resting)) {
            return RejectReason::DuplicateId;
        }
        result.resting_quantity = remaining;
    } else {
        result.cancelled_quantity = remaining;
    }

    for (const auto& maker : result.cancelled_makers) {
        (void)cancel(maker.id);
    }
    for (const auto& trade : result.trades) {
        auto& maker = *by_id_.at(trade.maker_id).order;
        maker.quantity -= trade.quantity;
        if (maker.quantity == 0) {
            (void)cancel(trade.maker_id);
        }
    }
    if (!result.trades.empty()) {
        last_trade_price_ = result.trades.back().price_ticks;
    }
    return result;
}

bool OrderBook::add(const Order& order) {
    auto [entry, inserted] = by_id_.try_emplace(order.id);
    if (!inserted) {
        return false;
    }

    auto& levels = order.side == Side::Buy ? bids_ : asks_;
    auto level = levels.end();
    try {
        level = levels.try_emplace(order.price_ticks).first;
        auto& queue = level->second;
        entry->second = {level, queue.insert(queue.end(), order), next_arrival_++};
    } catch (...) {
        // Roll back the ID and any new level if allocation failed.
        if (level != levels.end() && level->second.empty()) {
            levels.erase(level);
        }
        by_id_.erase(entry);
        throw;
    }
    return true;
}

bool OrderBook::cancel(OrderId id) {
    const auto entry = by_id_.find(id);
    if (entry == by_id_.end()) {
        return false;
    }

    const auto level = entry->second.level;
    const auto order = entry->second.order;
    auto& levels = order->side == Side::Buy ? bids_ : asks_;
    auto& queue = level->second;
    queue.erase(order);
    if (queue.empty()) {
        levels.erase(level);
    }
    by_id_.erase(entry);
    return true;
}

}  // namespace uncross
