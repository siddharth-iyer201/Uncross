#include "order_book.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <tuple>

namespace uncross {
namespace {

// Individual quantities are uint64_t; summing several of them needs a wider type.
using Volume = __uint128_t;

struct Level {
    Volume bids{};
    Volume asks{};
};

}  // namespace

void OrderBook::begin_auction() {
    if (preopen_) throw std::logic_error("auction already open");
    preopen_ = true;
}

AuctionResult OrderBook::uncross(std::optional<PriceTicks> reference) {
    if (!preopen_) throw std::logic_error("no open auction");
    if (!reference) reference = last_trade_price_;

    // Working copies preserve price-time order and keep the live queues intact until commit.
    // The merged levels let us score every distinct supply/demand interval in a single sweep.
    std::vector<Order> buys, sells;
    std::map<PriceTicks, Level> levels;
    const auto collect = [&](const auto& side, auto& orders) {
        for (const auto& [price, queue] : side) {
            auto& level = levels[price];
            for (const auto& order : queue) {
                orders.push_back(order);
                (order.side == Side::Buy ? level.bids : level.asks) += order.quantity;
            }
        }
    };
    collect(std::views::reverse(bids_), buys);
    collect(asks_, sells);

    // Each successive crossing pair narrows the common feasible price interval.
    // Plan the maximum price-time allocation, removing only self-cancelled *remainders*
    // from price discovery. An earlier partial fill of the same maker still counts.
    AuctionResult result;
    auto bid = buys.begin();
    auto ask = sells.begin();
    while (bid != buys.end() && ask != sells.end() && bid->price_ticks >= ask->price_ticks) {
        const bool older_bid = by_id_.at(bid->id).arrival < by_id_.at(ask->id).arrival;
        auto& maker = older_bid ? *bid : *ask;
        auto& taker = older_bid ? *ask : *bid;
        if (maker.trader_id && maker.trader_id == taker.trader_id) {
            result.cancelled_makers.push_back(maker);
            auto& level = levels.at(maker.price_ticks);
            (older_bid ? level.bids : level.asks) -= maker.quantity;
            maker.quantity = 0;
        } else {
            const auto fill = std::min(bid->quantity, ask->quantity);
            result.trades.push_back({maker.id, taker.id, 0, fill});
            bid->quantity -= fill;
            ask->quantity -= fill;
        }
        if (!bid->quantity) ++bid;
        if (!ask->quantity) ++ask;
    }

    Volume demand = 0, supply = 0;
    for (const auto& [price, level] : levels) demand += level.bids;
    Volume best_volume = 0, best_imbalance = 0;
    std::uint64_t best_distance = 0;
    const auto score = [&](PriceTicks low, PriceTicks high) {
        const auto volume = std::min(demand, supply);
        if (!volume) return;
        const auto imbalance = std::max(demand, supply) - volume;
        const auto price = reference ? std::clamp(*reference, low, high) : low;
        const auto distance = reference ? tick_distance(price, *reference) : 0;
        // Intervals are visited in ascending order, so an exact tie keeps the lower tick.
        if (volume > best_volume || (volume == best_volume &&
            std::tie(imbalance, distance) < std::tie(best_imbalance, best_distance))) {
            best_volume = volume;
            best_imbalance = imbalance;
            best_distance = distance;
            result.clearing_price = price;
        }
    };
    for (auto it = levels.begin(); it != levels.end(); ++it) {
        const auto& [price, level] = *it;
        supply += level.asks;
        score(price, price);
        demand -= level.bids;
        const auto next = std::next(it);
        if (next != levels.end() && price + 1 < next->first) {
            score(price + 1, next->first - 1);
        }
    }

    // Update surviving nodes in place: partial fills keep both FIFO and ID-index positions.
    for (auto& trade : result.trades) trade.price_ticks = result.clearing_price.value();
    for (const auto* side : {&buys, &sells}) {
        for (const auto& order : *side) {
            if (order.quantity == 0) (void)cancel(order.id);
            else by_id_.at(order.id).order->quantity = order.quantity;
        }
    }
    if (result.clearing_price) last_trade_price_ = result.clearing_price;
    preopen_ = false;
    return result;
}

}  // namespace uncross
