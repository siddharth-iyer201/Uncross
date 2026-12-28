#include "order_book.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

namespace {
using namespace uncross;
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;

constexpr int runs = 7;
constexpr std::size_t submissions = 10'000'000;
constexpr std::size_t initial_depth = 20'000;
constexpr int latency_batches = 10;
constexpr std::size_t resting = 100'000;
constexpr PriceTicks mid = 10'000;
constexpr PriceTicks spread_band = 100;
constexpr RiskLimits limits{.max_quantity = 10, .price_collar_ticks = 200};

void check(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

template <typename T>
T median(std::array<T, runs> samples) {
    std::sort(samples.begin(), samples.end());
    return samples[runs / 2];
}

// Alternate sides and rotate through the levels, 100 FIFO entries per price.
void populate(OrderBook& book, std::size_t count) {
    const auto levels_per_side = count / 200;
    for (std::size_t i = 0; i < count; ++i) {
        const auto distance = static_cast<PriceTicks>((i / 2) % levels_per_side + 1);
        const bool buy = i % 2 == 0;
        check(book.add({i + 1, buy ? Side::Buy : Side::Sell,
                        mid + (buy ? -distance : distance), 5, i % 4096}),
              "duplicate seed order");
    }
    check(book.size() == count && book.bids().size() == levels_per_side &&
          book.asks().size() == levels_per_side, "unexpected starting book");
}

enum class Kind { Limit, Market, IOC, FOK, Cancel };

struct Request {
    OrderId id;
    PriceTicks price;
    Quantity quantity;
    Side side;
    Kind kind;
};

struct Counts {
    std::size_t trades{};
    std::size_t rejections{};
    std::size_t cancels{};
    bool operator==(const Counts&) const = default;
};

void execute(OrderBook& book, const Request& request, Counts& counts) {
    if (request.kind == Kind::Cancel) {
        check(book.cancel(request.id), "cancel missed a live order");
        ++counts.cancels;
        return;
    }
    const Order order{request.id, request.side, request.price, request.quantity, request.id % 4096};
    const auto submit = [&]() -> SubmitResult {
        switch (request.kind) {
            case Kind::Limit: return book.submit_limit(order);
            case Kind::Market: return book.submit_market(order.id, order.side, order.quantity,
                                                         order.trader_id);
            case Kind::IOC: return book.submit_ioc(order);
            case Kind::FOK: return book.submit_fok(order);
            case Kind::Cancel: throw std::logic_error("unexpected cancel");
        }
        throw std::logic_error("unknown request");
    };
    const auto result = submit();
    if (result) counts.trades += result->trades.size();
    else ++counts.rejections;
}

struct Flow {
    // Retain a flat trace so generation and live-cancel selection aren't timed.
    std::vector<Request> requests;
    Counts expected;
    std::size_t passive_limits{};
    std::size_t min_depth = initial_depth;
    std::size_t max_depth = initial_depth;
    std::size_t final_depth{};
};

Request live_cancel(const OrderBook& book, PriceTicks distance) {
    // Cancel on the thicker side to prevent a long random walk draining one side.
    std::size_t bids = 0;
    for (const auto& [price, queue] : book.bids()) bids += queue.size();
    const bool buy = bids > book.size() / 2;
    const auto& levels = buy ? book.bids() : book.asks();
    check(!levels.empty(), "mixed flow exhausted a side");
    auto level = levels.lower_bound(mid + (buy ? -distance : distance));
    if (level == levels.end()) --level;
    const auto& maker = level->second.back();
    return {maker.id, 0, 0, maker.side, Kind::Cancel};
}

Flow prepare_flow() {
    std::mt19937_64 rng(42);
    OrderBook planner(limits);
    populate(planner, initial_depth);
    Flow flow;
    flow.requests.reserve(submissions + submissions / 10);
    for (std::size_t i = 1; i <= submissions; ++i) {
        const Side side = rng() % 2 ? Side::Buy : Side::Sell;
        const auto draw = rng() % 100;
        const Kind kind = draw < 70 ? Kind::Limit : draw < 80 ? Kind::Market :
                          draw < 90 ? Kind::IOC : Kind::FOK;
        // Keep 70% limits, shifting some from passive to crossing above the target depth.
        const bool passive = draw < (planner.size() < initial_depth ? 60u : 50u);
        flow.passive_limits += passive;
        const PriceTicks offset = passive ? -static_cast<PriceTicks>(1 + rng() % spread_band)
                                          : spread_band;
        const auto price = mid + (side == Side::Buy ? offset : -offset);
        flow.requests.push_back({initial_depth + i, price, 1 + rng() % 10, side, kind});
        execute(planner, flow.requests.back(), flow.expected);
        flow.max_depth = std::max(flow.max_depth, planner.size());

        if (i % 10 == 0) {
            const auto distance = static_cast<PriceTicks>(1 + rng() % spread_band);
            flow.requests.push_back(live_cancel(planner, distance));
            execute(planner, flow.requests.back(), flow.expected);
        }
        flow.min_depth = std::min(flow.min_depth, planner.size());
    }
    flow.final_depth = planner.size();
    check(flow.expected.cancels == submissions / 10 && flow.expected.trades > submissions / 4 &&
          flow.expected.rejections == 0, "invalid mixed flow");
    check(flow.min_depth > initial_depth * 9 / 10 && flow.max_depth < initial_depth * 11 / 10,
          "book depth drifted by more than 10%");
    return flow;
}

std::int64_t mixed_ns(const Flow& flow) {
    OrderBook book(limits);
    populate(book, initial_depth);
    Counts counts;
    const auto start = Clock::now();
    for (const auto& request : flow.requests) execute(book, request, counts);
    const auto stop = Clock::now();
    check(counts == flow.expected && book.size() == flow.final_depth, "mixed replay drift");
    return std::chrono::duration_cast<Ns>(stop - start).count();
}

struct Latency {
    std::int64_t p50;
    std::int64_t p99;
};

Latency percentiles(std::vector<std::int64_t>& samples) {
    std::sort(samples.begin(), samples.end());
    // Nearest rank (both sample counts are multiples of 100).
    return {samples[samples.size() / 2 - 1], samples[samples.size() * 99 / 100 - 1]};
}

Order crossing_order(std::size_t i) {
    const bool buy = i % 2 == 0;
    return {initial_depth + i + 1, buy ? Side::Buy : Side::Sell,
            mid + (buy ? spread_band : -spread_band), 5, 4096};
}

Latency crossing_latency() {
    // Collect durations before sorting so quantile computation stays outside each sample.
    std::vector<std::int64_t> samples;
    samples.reserve(initial_depth * latency_batches);
    for (int batch = 0; batch < latency_batches; ++batch) {
        OrderBook book(limits);
        populate(book, initial_depth);
        for (std::size_t i = 0; i < initial_depth; ++i) {
            const auto order = crossing_order(i);
            const auto start = Clock::now();
            const auto result = book.submit_limit(order);
            const auto stop = Clock::now();
            check(result && result->trades.size() == 1 && result->trades.front().quantity == 5,
                  "latency sample was not a single complete fill");
            samples.push_back(std::chrono::duration_cast<Ns>(stop - start).count());
        }
        check(book.size() == 0, "latency batch did not drain");
    }
    return percentiles(samples);
}

// Independent scale check for clocks whose resolution is close to the per-call latency.
double batched_crossing_mean() {
    Ns elapsed{};
    std::size_t trades = 0;
    for (int batch = 0; batch < latency_batches; ++batch) {
        OrderBook book(limits);
        populate(book, initial_depth);
        const auto start = Clock::now();
        for (std::size_t i = 0; i < initial_depth; ++i) {
            const auto result = book.submit_limit(crossing_order(i));
            trades += result->trades.size();
        }
        elapsed += std::chrono::duration_cast<Ns>(Clock::now() - start);
        check(book.size() == 0, "batched latency check did not drain");
    }
    check(trades == initial_depth * latency_batches, "unexpected batched trade count");
    return static_cast<double>(elapsed.count()) / trades;
}

Latency timer_baseline() {
    std::vector<std::int64_t> samples(100'000);
    for (auto& sample : samples) {
        const auto start = Clock::now();
        const auto stop = Clock::now();
        sample = std::chrono::duration_cast<Ns>(stop - start).count();
    }
    return percentiles(samples);
}

std::size_t live_heap_bytes() {
#if defined(__APPLE__)
    malloc_statistics_t stats{};
    malloc_zone_statistics(nullptr, &stats);
    return stats.size_in_use;
#elif defined(__GLIBC__) && __GLIBC_PREREQ(2, 33)
    const auto stats = mallinfo2();
    return stats.uordblks + stats.hblkhd;
#else
    throw std::runtime_error("heap metric requires macOS or glibc 2.33+");
#endif
}

std::size_t resting_bytes() {
    OrderBook book;
    const auto before = live_heap_bytes();
    populate(book, resting);
    const auto after = live_heap_bytes();
    check(after >= before + resting * sizeof(Order), "implausible live heap delta");
    return after - before;
}
}  // namespace

int main() {
    try {
        const auto flow = prepare_flow();
        // One complete untimed rehearsal, each measurement starting with a fresh book.
        mixed_ns(flow);
        crossing_latency();
        batched_crossing_mean();
        resting_bytes();
        const auto baseline = timer_baseline();
        std::array<std::int64_t, runs> durations{}, p50{}, p99{};
        std::array<double, runs> batch_mean{};
        std::array<std::size_t, runs> bytes{};
        for (int run = 0; run < runs; ++run) {
            durations[run] = mixed_ns(flow);
            const auto latency = crossing_latency();
            p50[run] = latency.p50;
            p99[run] = latency.p99;
            batch_mean[run] = batched_crossing_mean();
            bytes[run] = resting_bytes();
        }

        std::cout << "mixed: submissions=" << submissions << " cancels=" << flow.expected.cancels
                  << " trades=" << flow.expected.trades << " rejections=" << flow.expected.rejections
                  << " passive_limits=" << flow.passive_limits
                  << " depth_range=" << flow.min_depth << ".." << flow.max_depth
                  << " final_depth=" << flow.final_depth << '\n'
                  << "back-to-back clock reads (not subtracted): p50=" << baseline.p50
                  << " ns p99=" << baseline.p99 << " ns\n"
                  << "run mixed_ns crossing_p50_ns crossing_p99_ns batch_mean_ns heap_delta_bytes\n";
        for (int i = 0; i < runs; ++i) {
            std::cout << i + 1 << ' ' << durations[i] << ' ' << p50[i] << ' ' << p99[i]
                      << ' ' << batch_mean[i] << ' ' << bytes[i] << '\n';
        }
        std::cout << "medians: mixed_ns=" << median(durations) << std::fixed
                  << std::setprecision(2) << " orders/sec=" << submissions * 1e9 / median(durations)
                  << " p50_ns=" << median(p50) << " p99_ns=" << median(p99)
                  << " batch_mean_ns=" << median(batch_mean)
                  << " resting=" << resting << " heap_delta_bytes=" << median(bytes)
                  << std::setprecision(5) << " bytes/order=" << double(median(bytes)) / resting
                  << '\n';
    } catch (const std::exception& error) {
        std::cerr << "benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
