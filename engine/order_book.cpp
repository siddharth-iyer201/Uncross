#include "order_book.hpp"

#include <algorithm>
#include <ranges>

namespace uncross {

std::optional<MatchResult> OrderBook::submit_limit(const Order& order) {
    return match(order.id, order.side, order.quantity, order.price_ticks);
}

std::optional<MatchResult> OrderBook::submit_market(OrderId id, Side side, Quantity quantity) {
    return match(id, side, quantity, std::nullopt);
}

std::optional<MatchResult> OrderBook::match(OrderId id, Side side, Quantity remaining,
                                             std::optional<PriceTicks> limit) {
    if (by_id_.contains(id)) {
        return std::nullopt;
    }

    // Plan fills before changing the book so allocation failure cannot lose a trade.
    MatchResult result;
    const auto collect = [&](const auto& levels) {
        for (const auto& [price, queue] : levels) {
            if (limit && (side == Side::Buy ? price > *limit : price < *limit)) {
                break;
            }
            for (const auto& maker : queue) {
                if (remaining == 0) {
                    return;
                }
                const auto quantity = std::min(remaining, maker.quantity);
                result.trades.push_back({maker.id, id, price, quantity});
                remaining -= quantity;
            }
        }
    };

    if (side == Side::Buy) {
        collect(asks_);
    } else {
        collect(std::views::reverse(bids_));
    }

    if (limit && remaining > 0) {
        if (!add({id, side, *limit, remaining})) {
            return std::nullopt;
        }
        result.resting_quantity = remaining;
    } else {
        result.cancelled_quantity = remaining;
    }

    for (const auto& trade : result.trades) {
        auto& maker = *by_id_.at(trade.maker_id).order;
        maker.quantity -= trade.quantity;
        if (maker.quantity == 0) {
            (void)cancel(trade.maker_id);
        }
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
        entry->second = {level, queue.insert(queue.end(), order)};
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

    const auto [level, order] = entry->second;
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
