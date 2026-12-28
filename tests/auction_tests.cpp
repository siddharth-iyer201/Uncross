#include "order_book.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace uncross;

#define CHECK(...)                                                    \
    do {                                                              \
        if (!(__VA_ARGS__)) {                                         \
            throw std::runtime_error("check failed: " #__VA_ARGS__);  \
        }                                                             \
    } while (false)

void enter(OrderBook& book, const Order& order) {
    const auto result = book.submit_limit(order);
    CHECK(result && result->trades.empty() && result->cancelled_makers.empty());
    CHECK(result->resting_quantity == order.quantity);
}

void volume() {
    OrderBook book;
    book.begin_auction();
    enter(book, {10, Side::Buy, 104, 4});
    enter(book, {20, Side::Sell, 100, 4});
    enter(book, {30, Side::Sell, 102, 6});
    enter(book, {40, Side::Buy, 102, 6});
    CHECK(book.in_preopen() && book.size() == 4 && !book.last_trade_price());
    const auto result = book.uncross(100);
    // 10 at 102, only 4 anywhere else in the crossed interval.
    CHECK(result.clearing_price == 102);
    CHECK(result.trades == std::vector<Trade>{{10, 20, 102, 4}, {30, 40, 102, 6}});
    CHECK(!book.in_preopen() && book.size() == 0);
    CHECK(book.last_trade_price() == 102);
}

void imbalance() {
    OrderBook book;
    book.begin_auction();
    enter(book, {1, Side::Buy, 104, 5});
    enter(book, {2, Side::Buy, 102, 3});
    enter(book, {3, Side::Sell, 100, 5});
    enter(book, {4, Side::Sell, 104, 1});
    // Volume is 5 at every tick. Only 103 balances, despite reference 100.
    CHECK(book.uncross(100).clearing_price == 103);
    CHECK(book.bids().rbegin()->first == 102 && book.asks().begin()->first == 104);
}

void reference() {
    OrderBook book;
    const auto open = [&](std::optional<PriceTicks> ref) {
        book.begin_auction();
        enter(book, {1, Side::Sell, 100, 4});
        enter(book, {2, Side::Buy, 110, 4});
        return book.uncross(ref).clearing_price;
    };
    CHECK(open(std::nullopt) == 100);  // No reference: lowest equally good tick.
    CHECK(open(107) == 107);          // Supplied reference overrides last trade.
    CHECK(open(std::nullopt) == 107);
    CHECK(open(112) == 110);
}

void priority() {
    OrderBook book;
    book.begin_auction();
    enter(book, {90, Side::Sell, 101, 5});
    enter(book, {20, Side::Sell, 101, 4});
    enter(book, {30, Side::Sell, 99, 2});
    enter(book, {40, Side::Buy, 103, 4});
    const auto result = book.uncross(101);
    CHECK(result.trades == std::vector<Trade>{{30, 40, 101, 2}, {90, 40, 101, 2}});
    CHECK(book.asks().at(101) == OrderBook::OrderQueue{
        {90, Side::Sell, 101, 3}, {20, Side::Sell, 101, 4}});
    const auto next = book.submit_market(50, Side::Buy, 4);
    CHECK(next && next->trades == std::vector<Trade>{{90, 50, 101, 3}, {20, 50, 101, 1}});
    CHECK(book.cancel(20) && book.size() == 0);
}

void no_cross() {
    OrderBook book;
    book.begin_auction();
    CHECK(!book.uncross(50).clearing_price);
    CHECK(!book.in_preopen() && !book.last_trade_price());
    book.begin_auction();
    enter(book, {1, Side::Sell, 102, 2});
    const auto single = book.uncross();
    CHECK(!single.clearing_price && single.trades.empty());
    CHECK(book.asks().at(102).front().quantity == 2);
    book.begin_auction();
    enter(book, {2, Side::Buy, 101, 1});
    CHECK(!book.uncross(101).clearing_price);
    CHECK(book.size() == 2 && !book.last_trade_price());
}

void prevention() {
    OrderBook book;
    book.begin_auction();
    enter(book, {99, Side::Buy, 105, 10, 0});
    enter(book, {1, Side::Sell, 99, 3, 7});
    enter(book, {2, Side::Sell, 100, 1, 0});
    const auto result = book.uncross(105);
    CHECK(result.trades == std::vector<Trade>{{99, 1, 99, 3}});
    CHECK(result.cancelled_makers == std::vector<Order>{{99, Side::Buy, 105, 7, 0}});
    CHECK(book.size() == 1 && !book.cancel(99));

    // The older ask carried from the last auction is the resting order.
    book.begin_auction();
    enter(book, {3, Side::Buy, 105, 2, 0});
    const auto own = book.uncross();
    CHECK(own.trades.empty() && !own.clearing_price);
    CHECK(own.cancelled_makers == std::vector<Order>{{2, Side::Sell, 100, 1, 0}});
    CHECK(book.last_trade_price() == 99 && book.size() == 1);
}

void risk() {
    OrderBook book(RiskLimits{.max_quantity = 5, .price_collar_ticks = 2});
    book.begin_auction();
    enter(book, {1, Side::Sell, 100, 1});
    enter(book, {2, Side::Buy, 100, 1});
    CHECK(book.uncross().clearing_price == 100);

    book.begin_auction();
    CHECK(book.submit_market(3, Side::Buy, 1).error() == RejectReason::AuctionLimitOnly);
    CHECK(book.submit_ioc({3, Side::Buy, 100, 1}).error() == RejectReason::AuctionLimitOnly);
    CHECK(book.submit_fok({3, Side::Buy, 100, 1}).error() == RejectReason::AuctionLimitOnly);
    CHECK(book.submit_limit({3, Side::Sell, 100, 6}).error() == RejectReason::MaxQuantityExceeded);
    CHECK(book.submit_limit({3, Side::Buy, 103, 1}).error() == RejectReason::PriceCollarExceeded);
    enter(book, {3, Side::Buy, 102, 5});
    CHECK(book.submit_limit({3, Side::Sell, 100, 1}).error() == RejectReason::DuplicateId);
    enter(book, {4, Side::Sell, 98, 5});
    CHECK(book.cancel(4));
    CHECK(!book.uncross().clearing_price && book.last_trade_price() == 100);
    CHECK(book.size() == 1 && book.cancel(3));
}

void extremes() {
    OrderBook book;
    book.begin_auction();
    const auto maximum = std::numeric_limits<Quantity>::max();
    enter(book, {1, Side::Buy, std::numeric_limits<PriceTicks>::max(), maximum});
    enter(book, {2, Side::Sell, std::numeric_limits<PriceTicks>::min(), maximum});
    enter(book, {3, Side::Buy, 0, 1});
    enter(book, {4, Side::Sell, 0, 1});
    const auto result = book.uncross(std::numeric_limits<PriceTicks>::min());
    CHECK(result.clearing_price == 0);
    CHECK(result.trades == std::vector<Trade>{{1, 2, 0, maximum}, {3, 4, 0, 1}});
    CHECK(book.size() == 0);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const std::string_view name = argv[1];
    try {
        if (name == "volume") volume();
        else if (name == "imbalance") imbalance();
        else if (name == "reference") reference();
        else if (name == "priority") priority();
        else if (name == "no-cross") no_cross();
        else if (name == "prevention") prevention();
        else if (name == "risk") risk();
        else if (name == "extremes") extremes();
        else return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
