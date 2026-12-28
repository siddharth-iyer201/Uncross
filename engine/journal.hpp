#pragma once

#include "order_book.hpp"

#include <string>
#include <string_view>
#include <variant>

namespace uncross {

struct Submission {
    OrderType type;
    Order order;

    [[nodiscard]] SubmitResult apply(OrderBook& book) const;
};

struct Cancel {
    OrderId id;
};

struct BeginAuction {};

struct Uncross {
    std::optional<PriceTicks> reference;
};

// Keep only the original input: a cancel needs an ID, not a fabricated order.
using JournalEntry = std::variant<Submission, Cancel, BeginAuction, Uncross>;

// One ASCII record without the newline delimiter. No file I/O in the engine.
[[nodiscard]] std::string encode_entry(const JournalEntry& entry);
[[nodiscard]] JournalEntry decode_entry(std::string_view record);

}  // namespace uncross
