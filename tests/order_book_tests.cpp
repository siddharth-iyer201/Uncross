#include "order_book.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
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

bool valid_match(const OrderBook& book, const std::optional<MatchResult>& result,
                 Quantity submitted) {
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
    CHECK(!book.submit_limit({1, Side::Buy, 100, 4}));
    CHECK(!book.submit_market(1, Side::Buy, 3));
    CHECK(book.asks().at(100) == OrderBook::OrderQueue{maker});
    CHECK(book.bids().empty());
    CHECK(book.size() == 1);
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
    return 1;
}
