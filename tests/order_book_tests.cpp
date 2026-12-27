#include "order_book.hpp"

#include <cstdint>
#include <iostream>
#include <string_view>
#include <type_traits>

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

    // A crossed book is intentional until matching is implemented.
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
    return 1;
}
