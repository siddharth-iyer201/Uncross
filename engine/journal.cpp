#include "journal.hpp"

#include <charconv>
#include <stdexcept>

namespace uncross {
namespace {

char tag(OrderType type) {
    switch (type) {
        case OrderType::Limit:  return 'L';
        case OrderType::Market: return 'M';
        case OrderType::IOC:    return 'I';
        case OrderType::FOK:    return 'F';
    }
    throw std::invalid_argument("unknown order type");
}

OrderType order_type(std::string_view field) {
    if (field == "L") return OrderType::Limit;
    if (field == "M") return OrderType::Market;
    if (field == "I") return OrderType::IOC;
    if (field == "F") return OrderType::FOK;
    throw std::invalid_argument("unknown journal record type");
}

std::string_view take_field(std::string_view& record) {
    const auto end = record.find(' ');
    if (end == std::string_view::npos || end == 0) {
        throw std::invalid_argument("missing journal field");
    }
    const auto field = record.substr(0, end);
    record.remove_prefix(end + 1);
    return field;
}

template <typename T>
T number(std::string_view field) {
    T value{};
    const auto end = field.data() + field.size();
    const auto [next, error] = std::from_chars(field.data(), end, value);
    if (error != std::errc{} || next != end) {
        throw std::invalid_argument("invalid journal integer");
    }
    return value;
}

}  // namespace

SubmitResult Submission::apply(OrderBook& book) const {
    switch (type) {
        case OrderType::Limit:  return book.submit_limit(order);
        case OrderType::Market: return book.submit_market(order.id, order.side, order.quantity,
                                                          order.trader_id);
        case OrderType::IOC:    return book.submit_ioc(order);
        case OrderType::FOK:    return book.submit_fok(order);
    }
    throw std::invalid_argument("unknown order type");
}

std::string encode_entry(const JournalEntry& entry) {
    if (std::holds_alternative<BeginAuction>(entry)) return "B";
    if (const auto* uncross = std::get_if<Uncross>(&entry)) {
        return uncross->reference ? "U " + std::to_string(*uncross->reference) : "U -";
    }
    if (const auto* cancel = std::get_if<Cancel>(&entry)) {
        return "C " + std::to_string(cancel->id);
    }
    const auto& [type, order] = std::get<Submission>(entry);
    std::string record{tag(type)};
    record += ' ';
    record += std::to_string(order.id);
    record += order.side == Side::Buy ? " B " : " S ";
    record += std::to_string(order.price_ticks);
    record += ' ';
    record += std::to_string(order.quantity);
    record += ' ';
    record += order.trader_id ? std::to_string(*order.trader_id) : "-";
    return record;
}

JournalEntry decode_entry(std::string_view record) {
    if (record == "B") return BeginAuction{};
    const auto kind = take_field(record);
    if (kind == "U") {
        if (record == "-") return Uncross{std::nullopt};
        return Uncross{number<PriceTicks>(record)};
    }
    if (kind == "C") {
        return Cancel{number<OrderId>(record)};
    }
    const auto type = order_type(kind);
    const auto id = number<OrderId>(take_field(record));
    const auto side = take_field(record);
    if (side != "B" && side != "S") {
        throw std::invalid_argument("invalid journal side");
    }
    const auto price = number<PriceTicks>(take_field(record));
    if (type == OrderType::Market && price != 0) {
        throw std::invalid_argument("unexpected market price");
    }
    const auto quantity = number<Quantity>(take_field(record));
    Order order{id, side == "B" ? Side::Buy : Side::Sell, price, quantity};
    if (record != "-") {
        order.trader_id = number<TraderId>(record);
    }
    return Submission{type, order};
}

}  // namespace uncross
