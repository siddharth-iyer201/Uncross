#include "journaled_order_book.hpp"

#include <iostream>
#include <ranges>
#include <stdexcept>
#include <string>

namespace {
using namespace uncross;

SubmitResult submit(JournaledOrderBook& book, const Submission& input) {
    const auto& order = input.order;
    switch (input.type) {
        case OrderType::Limit: return book.submit_limit(order);
        case OrderType::Market:
            return book.submit_market(order.id, order.side, order.quantity, order.trader_id);
        case OrderType::IOC: return book.submit_ioc(order);
        case OrderType::FOK: return book.submit_fok(order);
    }
    throw std::logic_error("unknown order type");
}

const char* reason(RejectReason error) {
    switch (error) {
        case RejectReason::DuplicateId: return "DuplicateId";
        case RejectReason::MaxQuantityExceeded: return "MaxQuantityExceeded";
        case RejectReason::PriceCollarExceeded: return "PriceCollarExceeded";
        case RejectReason::InsufficientLiquidity: return "InsufficientLiquidity";
        case RejectReason::AuctionLimitOnly: return "AuctionLimitOnly";
    }
    throw std::logic_error("unknown rejection");
}

void levels(const auto& side, std::size_t depth) {
    // Sum just the requested levels from the live queues; no second book or snapshot copy.
    std::cout << '[';
    std::size_t count = 0;
    for (const auto& [price, orders] : side) {
        if (count == depth) break;
        Quantity total = 0;
        for (const auto& order : orders) total += order.quantity;
        if (count++) std::cout << ',';
        std::cout << '[' << price << ',' << total << ']';
    }
    std::cout << ']';
}

void emit(const OrderBook& book, std::size_t depth, const MatchResult& result = {}) {
    std::cout << R"({"depth":{"bids":)";
    levels(std::views::reverse(book.bids()), depth);
    std::cout << R"(,"asks":)";
    levels(book.asks(), depth);
    std::cout << R"(},"last_trade_price":)";
    if (const auto last = book.last_trade_price()) std::cout << *last;
    else std::cout << "null";
    std::cout << R"(,"resting_quantity":)" << result.resting_quantity
              << R"(,"cancelled_quantity":)" << result.cancelled_quantity
              << R"(,"trades":[)";
    bool comma = false;
    for (const auto& trade : result.trades) {
        if (comma) std::cout << ',';
        comma = true;
        std::cout << R"({"maker_id":)" << trade.maker_id << R"(,"taker_id":)" << trade.taker_id
                  << R"(,"price_ticks":)" << trade.price_ticks << R"(,"quantity":)"
                  << trade.quantity << '}';
    }
    std::cout << R"(],"cancelled_makers":[)";
    comma = false;
    for (const auto& maker : result.cancelled_makers) {
        if (comma) std::cout << ',';
        comma = true;
        std::cout << maker.id;
    }
    std::cout << "]}\n" << std::flush;
}
}  // namespace

// Only this process owns the book. One journal-format command in, one JSON result out.
int main(int argc, char** argv) {
    if (argc != 5) return 2;
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    try {
        const RiskLimits limits{std::stoull(argv[2]), std::stoull(argv[3])};
        const auto depth = std::stoull(argv[4]);
        JournaledOrderBook book(argv[1], limits);
        if (book.book().in_preopen()) throw std::runtime_error("expected a continuous trading journal");
        emit(book.book(), depth);
        std::string line;
        while (std::getline(std::cin, line)) {
            const auto input = decode_entry(line);
            if (const auto* cancel = std::get_if<Cancel>(&input)) {
                if (book.cancel(cancel->id)) emit(book.book(), depth);
                else std::cout << "{\"reject\":\"UnknownId\"}\n" << std::flush;
            } else {
                const auto result = submit(book, std::get<Submission>(input));
                if (result) emit(book.book(), depth, result.value());
                else std::cout << "{\"reject\":\"" << reason(result.error()) << "\"}\n" << std::flush;
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "matcher: " << error.what() << '\n';
        return 1;
    }
    return std::cin.eof() ? 0 : 1;
}
