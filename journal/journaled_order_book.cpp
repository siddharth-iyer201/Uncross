#include "journaled_order_book.hpp"

#include <stdexcept>

namespace uncross {
namespace {

void restore(const std::filesystem::path& path, OrderBook& book, std::vector<Trade>* trades) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open journal: " + path.string());
    }
    input.exceptions(std::ios::badbit);
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        try {
            // A missing terminator could be a torn write, even if the prefix parses.
            if (input.eof()) {
                throw std::invalid_argument("incomplete record");
            }
            const auto entry = decode_entry(line);
            if (const auto* cancel = std::get_if<Cancel>(&entry)) {
                if (!book.cancel(cancel->id)) {
                    throw std::invalid_argument("cancel of unknown order");
                }
                continue;
            }
            const auto result = std::get<Submission>(entry).apply(book);
            if (!result) {
                throw std::invalid_argument("previously accepted submission rejected");
            }
            if (trades) {
                trades->insert(trades->end(), result->trades.begin(), result->trades.end());
            }
        } catch (const std::invalid_argument& error) {
            throw std::runtime_error("journal line " + std::to_string(line_number) + ": " +
                                     error.what());
        }
    }
    if (!input.eof()) {
        throw std::runtime_error("cannot read journal: " + path.string());
    }
}

}  // namespace

ReplayResult replay_journal(const std::filesystem::path& path, RiskLimits limits) {
    ReplayResult result{OrderBook(limits), {}};
    restore(path, result.book, &result.trades);
    return result;
}

JournaledOrderBook::JournaledOrderBook(const std::filesystem::path& path, RiskLimits limits)
    : book_(limits), output_(path, std::ios::binary | std::ios::app) {
    output_.exceptions(std::ios::badbit | std::ios::failbit);
    restore(path, book_, nullptr);
}

void JournaledOrderBook::ensure_healthy() const {
    // An append failure may leave memory ahead of the file. Require recovery before reuse.
    if (!output_.is_open() || !output_) {
        throw std::runtime_error("journal unavailable; reopen before continuing");
    }
}

const OrderBook& JournaledOrderBook::book() const {
    ensure_healthy();
    return book_;
}

SubmitResult JournaledOrderBook::submit(const Submission& submission) {
    ensure_healthy();
    const auto record = encode_entry(submission) + '\n';
    auto result = submission.apply(book_);
    if (result) {
        output_ << record << std::flush;
    }
    return result;
}

SubmitResult JournaledOrderBook::submit_limit(const Order& order) {
    return submit({OrderType::Limit, order});
}

SubmitResult JournaledOrderBook::submit_market(OrderId id, Side side, Quantity quantity,
                                               std::optional<TraderId> trader_id) {
    return submit({OrderType::Market, {id, side, 0, quantity, trader_id}});
}

SubmitResult JournaledOrderBook::submit_ioc(const Order& order) {
    return submit({OrderType::IOC, order});
}

SubmitResult JournaledOrderBook::submit_fok(const Order& order) {
    return submit({OrderType::FOK, order});
}

bool JournaledOrderBook::cancel(OrderId id) {
    ensure_healthy();
    const auto record = encode_entry(Cancel{id}) + '\n';
    if (!book_.cancel(id)) {
        return false;
    }
    output_ << record << std::flush;
    return true;
}

}  // namespace uncross
