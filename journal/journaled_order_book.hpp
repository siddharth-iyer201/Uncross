#pragma once

#include "journal.hpp"

#include <filesystem>
#include <fstream>

namespace uncross {

struct ReplayResult {
    OrderBook book;
    // Only an explicit replay retains the entire trade sequence in memory.
    std::vector<Trade> trades;
};

[[nodiscard]] ReplayResult replay_journal(const std::filesystem::path& path,
                                          RiskLimits limits = {});

// Single writer. Opening an existing file recovers its book before accepting new inputs.
class JournaledOrderBook {
public:
    explicit JournaledOrderBook(const std::filesystem::path& path, RiskLimits limits = {});

    void begin_auction();
    [[nodiscard]] AuctionResult uncross(std::optional<PriceTicks> reference = std::nullopt);

    [[nodiscard]] SubmitResult submit_limit(const Order& order);
    [[nodiscard]] SubmitResult submit_market(OrderId id, Side side, Quantity quantity,
                                            std::optional<TraderId> trader_id = std::nullopt);
    [[nodiscard]] SubmitResult submit_ioc(const Order& order);
    [[nodiscard]] SubmitResult submit_fok(const Order& order);
    [[nodiscard]] bool cancel(OrderId id);

    // No mutable access: raw insertion or cancellation would bypass the journal.
    [[nodiscard]] const OrderBook& book() const;

private:
    SubmitResult submit(const Submission& submission);
    void ensure_healthy() const;

    OrderBook book_;
    std::ofstream output_;
};

}  // namespace uncross
