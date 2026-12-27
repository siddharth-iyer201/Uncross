#include "order_book.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using namespace uncross;

static_assert(std::is_same_v<decltype(Order::price_ticks), std::int64_t>);

// Keep checks active even when the tests are built with NDEBUG.
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": " #condition "\n";   \
            return 1;                                                           \
        }                                                                       \
    } while (false)

int test_add() {
    OrderBook book;
    constexpr PriceTicks price = 9'007'199'254'740'993;
    const Order first{10, Side::Buy, price, 7};
    const Order second{2, Side::Buy, price, 4};
    const Order ask{3, Side::Sell, price - 1, 5};

    CHECK(book.add(first));
    CHECK(book.add(second));
    CHECK(book.add({4, Side::Buy, price - 1, 6}));
    CHECK(book.add(ask));

    // Raw add intentionally bypasses matching.
    CHECK(book.size() == 4);
    CHECK(book.bids().size() == 2);
    CHECK(book.bids().rbegin()->first == price);
    CHECK((book.bids().at(price) == OrderBook::OrderQueue{first, second}));
    CHECK(book.asks().at(price - 1) == OrderBook::OrderQueue{ask});
    return 0;
}

int test_cancel() {
    OrderBook book;
    const Order first{1, Side::Sell, 100, 8};
    const Order last{3, Side::Sell, 100, 2};
    CHECK(book.add(first));
    CHECK(book.add({2, Side::Sell, 100, 5}));
    CHECK(book.add(last));
    CHECK(book.add({4, Side::Buy, 100, 7}));

    CHECK(book.cancel(2));
    CHECK(book.size() == 3);
    CHECK((book.asks().at(100) == OrderBook::OrderQueue{first, last}));
    CHECK(book.cancel(1));
    CHECK(book.cancel(3));
    CHECK(book.asks().empty());
    CHECK(book.bids().at(100).front().id == 4);
    CHECK(book.cancel(4));
    CHECK(book.bids().empty());
    CHECK(book.size() == 0);
    return 0;
}

int test_duplicate_id() {
    OrderBook book;
    const Order original{1, Side::Buy, 99, 10};
    CHECK(book.add(original));
    CHECK(!book.add(original));
    CHECK(!book.add({1, Side::Sell, 101, 20}));
    CHECK(book.size() == 1);
    CHECK(book.bids().at(99) == OrderBook::OrderQueue{original});
    CHECK(book.asks().empty());
    CHECK(book.cancel(original.id));
    CHECK(book.bids().empty());
    return 0;
}

int test_unknown_id() {
    OrderBook book;
    const Order resting{1, Side::Sell, 102, 12};
    CHECK(!book.cancel(42));
    CHECK(book.add(resting));
    CHECK(!book.cancel(42));
    CHECK(book.size() == 1);
    CHECK(book.asks().at(102) == OrderBook::OrderQueue{resting});
    CHECK(book.cancel(resting.id));
    CHECK(!book.cancel(resting.id));
    CHECK(book.size() == 0);
    return 0;
}

bool valid_match(const OrderBook& book, const SubmitResult& result, Quantity submitted) {
    if (!result || (!book.bids().empty() && !book.asks().empty() &&
                    book.bids().rbegin()->first >= book.asks().begin()->first)) {
        return false;
    }
    for (const auto& trade : result->trades) {
        if (trade.quantity == 0 || trade.quantity > submitted) {
            return false;
        }
        submitted -= trade.quantity;
    }
    return result->resting_quantity <= submitted &&
           result->cancelled_quantity == submitted - result->resting_quantity;
}

int test_full_fill() {
    OrderBook book;
    const auto bid = book.submit_limit({1, Side::Buy, 100, 7});
    CHECK(valid_match(book, bid, 7));
    CHECK(bid->trades.empty());
    CHECK(bid->resting_quantity == 7);

    const auto sell = book.submit_limit({2, Side::Sell, 100, 7});
    CHECK(valid_match(book, sell, 7));
    CHECK((sell->trades == std::vector<Trade>{{1, 2, 100, 7}}));
    CHECK(book.bids().empty());
    CHECK(book.asks().empty());
    CHECK(book.size() == 0);
    CHECK(!book.cancel(1));
    CHECK(!book.cancel(2));
    return 0;
}

int test_partial_fill() {
    OrderBook book;
    CHECK(book.add({1, Side::Sell, 102, 6}));
    CHECK(book.add({2, Side::Sell, 100, 4}));
    const auto buy = book.submit_limit({3, Side::Buy, 101, 10});
    CHECK(valid_match(book, buy, 10));
    CHECK((buy->trades == std::vector<Trade>{{2, 3, 100, 4}}));
    CHECK(buy->resting_quantity == 6);
    CHECK((book.bids().at(101).front() == Order{3, Side::Buy, 101, 6}));
    CHECK(book.asks().at(102).front().quantity == 6);
    CHECK(book.size() == 2);

    const auto sell = book.submit_limit({4, Side::Sell, 101, 2});
    CHECK(valid_match(book, sell, 2));
    CHECK((sell->trades == std::vector<Trade>{{3, 4, 101, 2}}));
    CHECK(book.bids().at(101).front().quantity == 4);
    CHECK(book.cancel(3));
    CHECK(book.bids().empty());
    return 0;
}

int test_price_improvement() {
    OrderBook book;
    CHECK(book.add({1, Side::Buy, 99, 8}));
    CHECK(book.add({2, Side::Buy, 102, 3}));
    CHECK(book.add({3, Side::Buy, 105, 2}));
    const auto sell = book.submit_limit({4, Side::Sell, 100, 6});
    CHECK(valid_match(book, sell, 6));
    CHECK((sell->trades == std::vector<Trade>{{3, 4, 105, 2}, {2, 4, 102, 3}}));
    CHECK(sell->resting_quantity == 1);
    CHECK((book.asks().at(100).front() == Order{4, Side::Sell, 100, 1}));
    CHECK(book.bids().at(99).front().quantity == 8);
    return 0;
}

int test_fifo() {
    OrderBook book;
    CHECK(book.add({30, Side::Sell, 101, 5}));
    CHECK(book.add({10, Side::Sell, 101, 4}));
    const auto first = book.submit_limit({1, Side::Buy, 101, 2});
    CHECK(valid_match(book, first, 2));
    CHECK((first->trades == std::vector<Trade>{{30, 1, 101, 2}}));

    const auto second = book.submit_market(2, Side::Buy, 5);
    CHECK(valid_match(book, second, 5));
    CHECK((second->trades == std::vector<Trade>{{30, 2, 101, 3}, {10, 2, 101, 2}}));
    CHECK((book.asks().at(101) == OrderBook::OrderQueue{{10, Side::Sell, 101, 2}}));
    CHECK(!book.cancel(30));
    CHECK(book.cancel(10));
    return 0;
}

int test_empty_market() {
    OrderBook book;
    const auto buy = book.submit_market(1, Side::Buy, 9);
    CHECK(valid_match(book, buy, 9));
    CHECK(buy->trades.empty());
    CHECK(buy->cancelled_quantity == 9);
    CHECK(book.size() == 0);
    CHECK(!book.cancel(1));
    return 0;
}

int test_market_walk() {
    OrderBook book;
    CHECK(book.add({1, Side::Buy, 97, 4}));
    CHECK(book.add({2, Side::Buy, 100, 3}));
    CHECK(book.add({3, Side::Sell, 103, 8}));
    const auto sell = book.submit_market(4, Side::Sell, 12);
    CHECK(valid_match(book, sell, 12));
    CHECK((sell->trades == std::vector<Trade>{{2, 4, 100, 3}, {1, 4, 97, 4}}));
    CHECK(sell->cancelled_quantity == 5);
    CHECK(book.bids().empty());
    CHECK(book.asks().at(103).front().quantity == 8);
    CHECK(book.size() == 1);
    CHECK(!book.cancel(4));
    return 0;
}

int test_duplicate_submit() {
    OrderBook book;
    const Order maker{1, Side::Sell, 100, 3};
    CHECK(book.add(maker));
    const auto duplicate = book.submit_limit({1, Side::Buy, 100, 4});
    CHECK(!duplicate && duplicate.error() == RejectReason::DuplicateId);
    CHECK(!book.submit_market(1, Side::Buy, 3));
    CHECK(book.asks().at(100) == OrderBook::OrderQueue{maker});
    CHECK(book.bids().empty());
    CHECK(book.size() == 1);
    return 0;
}

int test_ioc_partial() {
    OrderBook book;
    CHECK(book.add({1, Side::Sell, 100, 3}));
    CHECK(book.add({2, Side::Sell, 102, 6}));
    const auto buy = book.submit_ioc({3, Side::Buy, 101, 8});
    CHECK(valid_match(book, buy, 8));
    CHECK((buy->trades == std::vector<Trade>{{1, 3, 100, 3}}));
    CHECK(buy->cancelled_quantity == 5);
    CHECK(buy->resting_quantity == 0);
    CHECK(book.bids().empty());
    CHECK(book.asks().at(102).front().quantity == 6);
    CHECK(!book.cancel(3));
    CHECK(book.last_trade_price() == 100);
    return 0;
}

int test_fok_fill() {
    OrderBook book;
    const Order own{2, Side::Buy, 103, 4, 20};
    CHECK(book.add({1, Side::Buy, 103, 2, 10}));
    CHECK(book.add(own));
    CHECK(book.add({3, Side::Buy, 101, 5, 30}));
    const auto sell = book.submit_fok({4, Side::Sell, 101, 6, 20});
    CHECK(valid_match(book, sell, 6));
    CHECK((sell->trades == std::vector<Trade>{{1, 4, 103, 2}, {3, 4, 101, 4}}));
    CHECK(sell->cancelled_makers == std::vector<Order>{own});
    CHECK(sell->cancelled_quantity == 0);
    CHECK(sell->resting_quantity == 0);
    CHECK(book.size() == 1);
    CHECK(book.bids().at(101).front().quantity == 1);
    CHECK(book.last_trade_price() == 101);
    return 0;
}

int test_fok_atomic() {
    OrderBook book;
    CHECK(book.add({10, Side::Buy, 97, 1}));
    CHECK(valid_match(book, book.submit_market(11, Side::Sell, 1), 1));
    CHECK(book.last_trade_price() == 97);
    CHECK(book.add({1, Side::Sell, 100, 2, 10}));
    CHECK(book.add({2, Side::Sell, 100, 8, 20}));
    CHECK(book.add({3, Side::Sell, 101, 1, 30}));
    CHECK(book.add({4, Side::Sell, 102, 9, 30}));
    CHECK(book.add({5, Side::Buy, 99, 3, 10}));
    const auto bids = book.bids();
    const auto asks = book.asks();

    // An ordinary shortfall and one caused by excluding our own liquidity.
    for (const auto& order : {Order{6, Side::Buy, 101, 12, 40},
                              Order{6, Side::Buy, 101, 4, 20}}) {
        const auto buy = book.submit_fok(order);
        CHECK(!buy && buy.error() == RejectReason::InsufficientLiquidity);
        CHECK(book.bids() == bids);
        CHECK(book.asks() == asks);
        CHECK(book.size() == 5);
        CHECK(book.last_trade_price() == 97);
        CHECK(!book.cancel(6));
    }
    // The ID index must still point into the original queues.
    for (OrderId id = 1; id <= 5; ++id) {
        CHECK(book.cancel(id));
    }
    CHECK(book.bids().empty() && book.asks().empty());
    return 0;
}

int test_price_collar() {
    OrderBook book(RiskLimits{.price_collar_ticks = 5});
    CHECK(!book.last_trade_price());
    CHECK(valid_match(book, book.submit_limit({1, Side::Sell, 100, 3}), 3));
    CHECK(!book.last_trade_price());
    CHECK(valid_match(book, book.submit_market(2, Side::Buy, 1), 1));
    CHECK(book.last_trade_price() == 100);

    const auto high = book.submit_limit({3, Side::Buy, 106, 2});
    CHECK(!high && high.error() == RejectReason::PriceCollarExceeded);
    const auto low = book.submit_ioc({4, Side::Sell, 94, 1});
    CHECK(!low && low.error() == RejectReason::PriceCollarExceeded);
    CHECK(book.asks().at(100).front().quantity == 2);
    CHECK(book.last_trade_price() == 100);

    CHECK(valid_match(book, book.submit_limit({5, Side::Buy, 95, 1}), 1));
    CHECK(valid_match(book, book.submit_fok({6, Side::Buy, 105, 2}), 2));
    CHECK(book.size() == 1);
    CHECK(book.last_trade_price() == 100);

    CHECK(valid_match(book, book.submit_market(7, Side::Sell, 1), 1));
    CHECK(book.last_trade_price() == 95);
    const auto outside_new_band = book.submit_limit({8, Side::Buy, 101, 1});
    CHECK(!outside_new_band && outside_new_band.error() == RejectReason::PriceCollarExceeded);
    return 0;
}

int test_collar_extremes() {
    OrderBook book(RiskLimits{.price_collar_ticks = 1});
    CHECK(book.add({1, Side::Buy, std::numeric_limits<PriceTicks>::min(), 1}));
    CHECK(valid_match(book, book.submit_market(2, Side::Sell, 1), 1));
    const auto buy = book.submit_fok({3, Side::Buy, std::numeric_limits<PriceTicks>::max(), 1});
    CHECK(!buy && buy.error() == RejectReason::PriceCollarExceeded);
    CHECK(book.size() == 0);
    return 0;
}

int test_max_quantity() {
    OrderBook book(RiskLimits{.max_quantity = 5});
    const Order ask{1, Side::Sell, 100, 5, 9};
    CHECK(valid_match(book, book.submit_limit(ask), 5));
    const auto market = book.submit_market(2, Side::Buy, 6, 9);
    CHECK(!market && market.error() == RejectReason::MaxQuantityExceeded);
    const auto limit = book.submit_limit({3, Side::Buy, 100, 6, 8});
    CHECK(!limit && limit.error() == RejectReason::MaxQuantityExceeded);
    CHECK(book.asks().at(100) == OrderBook::OrderQueue{ask});
    CHECK(book.bids().empty());
    CHECK(!book.last_trade_price());
    return 0;
}

int test_self_trade() {
    OrderBook book;
    const Order own{1, Side::Sell, 99, 7, 0};
    CHECK(valid_match(book, book.submit_limit(own), 7));
    CHECK(book.add({2, Side::Sell, 100, 3, 8}));
    const auto buy = book.submit_limit({3, Side::Buy, 101, 5, 0});
    CHECK(valid_match(book, buy, 5));
    CHECK(buy->cancelled_makers == std::vector<Order>{own});
    CHECK((buy->trades == std::vector<Trade>{{2, 3, 100, 3}}));
    CHECK(buy->resting_quantity == 2);
    CHECK(!book.cancel(1));
    const Order remainder{3, Side::Buy, 101, 2, 0};
    CHECK(book.bids().at(101).front() == remainder);

    const auto sell = book.submit_market(4, Side::Sell, 1, 0);
    CHECK(valid_match(book, sell, 1));
    CHECK(sell->trades.empty());
    CHECK(sell->cancelled_makers == std::vector<Order>{remainder});
    CHECK(sell->cancelled_quantity == 1);
    CHECK(book.size() == 0);
    CHECK(book.last_trade_price() == 100);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 1;
    }
    const std::string_view name = argv[1];
    if (name == "add") return test_add();
    if (name == "cancel") return test_cancel();
    if (name == "duplicate-id") return test_duplicate_id();
    if (name == "unknown-id") return test_unknown_id();
    if (name == "full-fill") return test_full_fill();
    if (name == "partial-fill") return test_partial_fill();
    if (name == "price-improvement") return test_price_improvement();
    if (name == "fifo") return test_fifo();
    if (name == "empty-market") return test_empty_market();
    if (name == "market-walk") return test_market_walk();
    if (name == "duplicate-submit") return test_duplicate_submit();
    if (name == "ioc-partial") return test_ioc_partial();
    if (name == "fok-fill") return test_fok_fill();
    if (name == "fok-atomic") return test_fok_atomic();
    if (name == "price-collar") return test_price_collar();
    if (name == "collar-extremes") return test_collar_extremes();
    if (name == "max-quantity") return test_max_quantity();
    if (name == "self-trade") return test_self_trade();
    return 1;
}
