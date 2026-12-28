#include "journal.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace uncross;

std::optional<std::uint64_t> limit(std::string_view arg) {
    if (arg == "-") return std::nullopt;
    return std::stoull(std::string(arg));
}

const char* reason(RejectReason error) {
    switch (error) {
        case RejectReason::DuplicateId: return "DuplicateId";
        case RejectReason::MaxQuantityExceeded: return "MaxQuantityExceeded";
        case RejectReason::PriceCollarExceeded: return "PriceCollarExceeded";
        case RejectReason::InsufficientLiquidity: return "InsufficientLiquidity";
        case RejectReason::AuctionLimitOnly: return "AuctionLimitOnly";
    }
    throw std::logic_error("unhandled rejection");
}

void print_order(const Order& order) {
    std::cout << ' ' << order.id << (order.side == Side::Buy ? " B " : " S ")
              << order.price_ticks << ' ' << order.quantity << ' ';
    if (order.trader_id) std::cout << *order.trader_id;
    else std::cout << '-';
}

void print_executions(const auto& result) {
    for (const auto& trade : result.trades) {
        std::cout << " T " << trade.maker_id << ' ' << trade.taker_id << ' '
                  << trade.price_ticks << ' ' << trade.quantity;
    }
    for (const auto& maker : result.cancelled_makers) {
        std::cout << " X";
        print_order(maker);
    }
}

void apply_entry(OrderBook& book, const JournalEntry& entry) {
    if (std::holds_alternative<BeginAuction>(entry)) {
        book.begin_auction();
        std::cout << 'B';
        return;
    }
    if (const auto* uncross = std::get_if<Uncross>(&entry)) {
        const auto result = book.uncross(uncross->reference);
        std::cout << "U ";
        if (result.clearing_price) std::cout << *result.clearing_price;
        else std::cout << '-';
        print_executions(result);
        return;
    }
    if (const auto* cancel = std::get_if<Cancel>(&entry)) {
        std::cout << "C " << book.cancel(cancel->id);
        return;
    }
    const auto result = std::get<Submission>(entry).apply(book);
    if (!result) {
        std::cout << "R " << reason(result.error());
        return;
    }
    std::cout << "A " << result->resting_quantity << ' ' << result->cancelled_quantity;
    print_executions(result.value());
}

void print_snapshot(const OrderBook& book) {
    std::cout << " | ";
    if (const auto price = book.last_trade_price()) std::cout << *price;
    else std::cout << '-';
    std::cout << ' ' << book.size();
    for (const auto side : {Side::Buy, Side::Sell}) {
        const auto& levels = side == Side::Buy ? book.bids() : book.asks();
        for (const auto& [price, queue] : levels) {
            if (queue.empty()) throw std::logic_error("empty price level");
            for (const auto& order : queue) {
                if (order.side != side || order.price_ticks != price) {
                    throw std::logic_error("order in wrong price level");
                }
                print_order(order);
            }
        }
    }
    std::cout << '\n';
}
}  // namespace

// One process per seed. Use the journal codec for inputs, including rejected attempts.
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    try {
        OrderBook book(RiskLimits{limit(argv[1]), limit(argv[2])});
        std::string line;
        while (std::getline(std::cin, line)) {
            apply_entry(book, decode_entry(line));
            print_snapshot(book);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return std::cin.eof() ? 0 : 1;
}
