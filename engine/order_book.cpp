#include "order_book.hpp"

namespace uncross {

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
