#include "journaled_order_book.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace uncross;
using Path = std::filesystem::path;

#define CHECK(...)                                                    \
    do {                                                              \
        if (!(__VA_ARGS__)) {                                         \
            throw std::runtime_error("check failed: " #__VA_ARGS__);  \
        }                                                             \
    } while (false)

std::string contents(const Path& path) {
    std::ifstream file(path, std::ios::binary);
    CHECK(file);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void mixed(const Path& path) {
    const RiskLimits limits{.max_quantity = 20, .price_collar_ticks = 10};
    JournaledOrderBook live(path, limits);
    std::vector<Trade> trades;
    const auto accept = [&](const SubmitResult& result) {
        CHECK(result);
        trades.insert(trades.end(), result->trades.begin(), result->trades.end());
    };

    accept(live.submit_limit({90, Side::Sell, 100, 3, 0}));
    accept(live.submit_limit({80, Side::Sell, 100, 5, 7}));
    accept(live.submit_limit({70, Side::Sell, 101, 1, 8}));
    accept(live.submit_limit({60, Side::Sell, 101, 4}));
    accept(live.submit_limit({50, Side::Sell, 101, 2, 7}));
    accept(live.submit_limit({30, Side::Sell, 101, 3, 0}));
    accept(live.submit_limit({40, Side::Buy, 98, 7, 9}));
    accept(live.submit_market(1, Side::Buy, 2, 0));  // Cancels maker 90 internally.

    const auto before_rejections = contents(path);
    CHECK(!live.submit_limit({80, Side::Sell, 100, 1}));
    CHECK(!live.submit_market(2, Side::Sell, 21));
    CHECK(!live.submit_limit({2, Side::Buy, 111, 1}));
    CHECK(!live.submit_fok({2, Side::Buy, 100, 4}));
    CHECK(!live.cancel(90));
    CHECK(contents(path) == before_rejections);

    accept(live.submit_ioc({2, Side::Buy, 100, 6}));
    accept(live.submit_fok({3, Side::Buy, 101, 2, 7}));
    CHECK(live.cancel(50));
    accept(live.submit_ioc({4, Side::Sell, 103, 1}));  // Accepted with no fills.

    const auto recorded = contents(path);
    CHECK(recorded ==
          "L 90 S 100 3 0\nL 80 S 100 5 7\nL 70 S 101 1 8\nL 60 S 101 4 -\n"
          "L 50 S 101 2 7\nL 30 S 101 3 0\nL 40 B 98 7 9\nM 1 B 0 2 0\n"
          "I 2 B 100 6 -\nF 3 B 101 2 7\nC 50\nI 4 S 103 1 -\n");
    CHECK(trades == std::vector<Trade>{{80, 1, 100, 2}, {80, 2, 100, 3},
                                       {70, 3, 101, 1}, {60, 3, 101, 1}});

    auto replay = replay_journal(path, limits);
    CHECK(replay.book.snapshot() == live.book().snapshot());
    CHECK(replay.trades == trades);
    CHECK(replay.book.last_trade_price() == 101);
    CHECK(replay.book.asks().at(101) == OrderBook::OrderQueue{
        {60, Side::Sell, 101, 3}, {30, Side::Sell, 101, 3, 0}});
    CHECK(replay.book.size() == 3);
    CHECK(replay.book.cancel(60));  // The rebuilt ID index is usable and independent.
    CHECK(live.book().size() == 3);
    CHECK(contents(path) == recorded);
}

void empty(const Path& path) {
    const JournaledOrderBook live(path);
    CHECK(std::filesystem::file_size(path) == 0);
    const auto replay = replay_journal(path);
    CHECK(replay.book.snapshot() == OrderBook{}.snapshot());
    CHECK(replay.book.size() == 0);
    CHECK(replay.trades.empty());
}

void auction(const Path& path) {
    {
        JournaledOrderBook live(path);
        live.begin_auction();
        CHECK(live.submit_limit({9, Side::Sell, 95, 6}));
        CHECK(live.submit_limit({2, Side::Buy, 105, 4}));
        CHECK(!live.submit_market(3, Side::Sell, 1));
    }
    JournaledOrderBook reopened(path);
    CHECK(reopened.book().in_preopen() && reopened.book().size() == 2);
    CHECK(reopened.uncross().clearing_price == 95);
    reopened.begin_auction();
    CHECK(reopened.submit_limit({3, Side::Buy, 105, 2}));
    CHECK(reopened.uncross(101).clearing_price == 101);
    reopened.begin_auction();
    CHECK(!reopened.uncross().clearing_price);
    const auto replay = replay_journal(path);
    CHECK(replay.book.snapshot() == reopened.book().snapshot());
    CHECK(replay.trades == std::vector<Trade>{{9, 2, 95, 4}, {9, 3, 101, 2}});
}

void restart_write(const Path& path) {
    JournaledOrderBook live(path);
    CHECK(live.submit_limit({std::numeric_limits<OrderId>::max(), Side::Buy,
                             std::numeric_limits<PriceTicks>::min(), 7, 0}));
    CHECK(live.submit_market(2, Side::Sell, 2));
}

void restart_reopen(const Path& path) {
    const auto original = contents(path);
    const auto id = std::numeric_limits<OrderId>::max();
    const auto price = std::numeric_limits<PriceTicks>::min();
    CHECK(!original.empty());
    {
        JournaledOrderBook live(path);
        CHECK(live.book().bids().at(price).front() == Order{id, Side::Buy, price, 5, 0});
        CHECK(live.book().last_trade_price() == price);
        CHECK(contents(path) == original);
        CHECK(live.submit_market(3, Side::Sell, 1, 1));
        CHECK(live.cancel(id));
        CHECK(live.book().size() == 0);
    }
    CHECK(contents(path).starts_with(original));
    const auto replay = replay_journal(path);
    CHECK(replay.book.size() == 0);
    CHECK(replay.book.last_trade_price() == price);
    CHECK(replay.trades == std::vector<Trade>{{id, 2, price, 2}, {id, 3, price, 1}});
}

void invalid(const Path& path) {
    for (const auto* bad : {"L 1 B 100 1 -", "M 2 S 0 -1 -\n", "C 9\n",
                            "L 1 B 100 1 -\nL 1 S 100 2 -\n"}) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << bad;
        try {
            JournaledOrderBook live(path);
        } catch (const std::runtime_error&) {
            CHECK(contents(path) == bad);
            continue;
        }
        throw std::runtime_error("accepted an invalid journal");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const std::string_view name = argv[1];
    const Path restart_path = "uncross-test-restart.log";
    const auto fresh = [](const Path& path, auto test) {
        std::filesystem::remove(path);
        test(path);
    };
    try {
        if (name == "mixed") fresh("uncross-test-mixed.log", mixed);
        else if (name == "empty") fresh("uncross-test-empty.log", empty);
        else if (name == "auction") fresh("uncross-test-auction.log", auction);
        else if (name == "invalid") fresh("uncross-test-invalid.log", invalid);
        else if (name == "restart_write") fresh(restart_path, restart_write);
        else if (name == "restart_reopen") restart_reopen(restart_path);
        else return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
