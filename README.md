# Uncross
Simulated stock exchange with a C++20 matching engine and an independent Python reference model.

## Status

Built: price-time priority order book with add/cancel, limit and market matching, IOC/FOK with atomic FOK rejection, price-collar and max-quantity risk checks, self-trade prevention (cancel resting), append-only order journal, deterministic replay, differential fuzz testing, an opt-in benchmark harness, and a single-price opening auction.

**Fuzz result:** Zero divergences across 1,000,000 order submissions plus 199,855
cancel requests, seeds 0–99 inclusive. Both implementations agreed on 394,249 trades,
204,980 submission rejections, and 32,986 self-trade cancellations. The full run took
11.049 seconds (Python 3.14.0, Release build). This measures the entire test harness,
not engine throughput or matching latency.

Planned: WebSocket server, market-maker bots, live dashboard.

## Opening auction
Call `begin_auction()` on `OrderBook` or `JournaledOrderBook`. Existing resting
orders participate. During pre-open, `submit_limit` queues orders without matching,
`cancel` remains available, and market/IOC/FOK submissions return `AuctionLimitOnly`.
Duplicate IDs, maximum quantity, and the collar against the last executed trade
are checked on entry as in continuous trading. A supplied auction reference does
not activate or shift the risk collar.

`uncross(reference)` opens continuous trading. Bids take highest price first,
asks lowest price first, and each level is FIFO. The earlier arrival across the
two sides is the maker, regardless of order ID. If the next crossing pair has the
same explicit trader ID, cancel the older order's remaining quantity and continue.
Only that remainder is excluded from price discovery; earlier fills still count.
Missing trader IDs never trigger prevention.

Every integer tick is eligible, including ticks between quoted prices. The engine
sweeps price levels and gaps where demand and supply are constant. The Session 7
tie-break order supersedes the earlier ordering in `SPEC.md`:

1. Maximize `min(buy quantity at or above the tick, sell quantity at or below it)`.
2. Minimize the absolute difference between those quantities.
3. Minimize distance to the supplied reference, or the last trade if omitted.
4. Choose the lower tick if still tied or no reference exists.

All trades execute at that one price, which becomes the last trade. With no
executable volume, `clearing_price` is empty and the last trade is unchanged.
Surviving orders keep their original limits and FIFO positions, including partial
fills. The journal records both phase transitions and any supplied reference,
so reopening during pre-open does not trigger continuous matching.

The Python check enumerates every tick on small books and compares the clearing
price, ordered trades, self-trade cancellations, and remaining queues. **50,000
auctions, seeds 0–49, zero divergences.** CTest runs a smaller 1,000-book check.
To reproduce the larger run:

```sh
cmake -S . -B build-auction -DCMAKE_BUILD_TYPE=Release
cmake --build build-auction --target fuzz_driver --parallel
python3 -B -m refmodel.auction_fuzz --engine build-auction/fuzz_driver --seeds 50 --books 1000
```

## Engine benchmarks
These Session 6 measurements predate the auction arrival index. They cover
single-threaded in-memory matching, not end-to-end exchange latency.
Inputs are pre-generated. There is no journal, file I/O, or network in the measured
path. The latency case is deliberately narrow: a warm book, one maker per fill.
The M4's 24 MHz timebase advances about 41.67 ns per tick, so the measured
percentiles fall into coarse clock bins, not single-nanosecond precision.

Measured on an Apple M4 (arm64, 4 performance + 6 efficiency cores, 16 GiB RAM),
macOS 27.3.1, Apple Clang 21.0.0 (`clang-2100.5.3.3`), CMake 4.5.1.
Engine and harness: Release `-O3 -DNDEBUG -std=c++20`. One full warmup excluded,
then seven runs on fresh books. Each figure is the median of its seven run values.

- **Mixed flow: 9,361,541.69 orders/sec.** Each run took 10,000,000 submissions
  plus 1,000,000 successful cancels in a median 1.068200125 s. Cancel time is
  included, but cancels do not count as orders. Seed 42 targets 70% limit and
  10% each market, IOC, and FOK, with quantities 1–10. The generator adjusts
  passive versus crossing limits to control depth. Observed: 19,933–20,069
  resting orders, 8,145,621 trades and zero rejections per run.
- **Crossing limits: p50 42 ns, p99 83 ns.** Nearest-rank percentiles from
  200,000 individually timed `submit_limit` calls per run, alternating sides
  and draining ten 20,000-order books. Each call fully matched five units
  against one maker. Timing ends upon return, before result destruction.
  Back-to-back clock reads measured p50 0 ns and p99 42 ns; nothing was
  subtracted. Timing whole batches separately gave a median mean of 43.19 ns
  per call, including loop and result cleanup.
- **Resting memory: 120.99584 bytes/order.** Adding 100,000 orders across
  1,000 price levels (500 per side) increased macOS allocator-reported live
  heap by 12,099,584 bytes versus an empty book. This includes FIFO nodes,
  price levels and the ID index. It is not RSS or `sizeof(Order)`.

Rerun from the repository root. `uncross_bench` is excluded from the default
build and CTest. It prints each run and the medians. The heap metric uses
`malloc_zone_statistics` on macOS or `mallinfo2` on glibc 2.33+.

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG"
cmake --build build-bench --target uncross_bench --parallel
./build-bench/uncross_bench
```

## Reference model and fuzz testing
From the repository root, with CMake 3.20+, a C++20 compiler, and Python 3.10+
(standard library only), build and run the fast suite:

```sh
cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=Release
cmake --build build-fuzz --parallel
ctest --test-dir build-fuzz --output-on-failure --stop-on-failure
```

CTest includes a small differential run (four seeds, 500 submissions each).
Run the million-order check separately:

```sh
python3 -B -m refmodel.fuzz --engine build-fuzz/fuzz_driver --seed 0 --seeds 100 --orders 10000
```

`--orders` counts submissions per seed, including rejected attempts. Cancels are extra.
Each seed starts with empty books. The low two bits of the seed independently enable
the maximum quantity (32) and price collar (5 ticks). The Python book scans a list in
arrival order and uses a stable price sort. The C++ driver sends the same inputs
through the existing engine using the journal format.

After every input the harness compares ordered trades, rejection reasons, cancel
results, residual quantities, self-trade cancellations, and the full FIFO snapshot
including last trade price. The first mismatch stops the run and prints the seed,
risk settings, both outputs, and the shortest failing input prefix. To rerun one
seed, set `--seed` to its number and `--seeds 1`.

## Order submission
Use `submit_limit`, `submit_market`, `submit_ioc`, or `submit_fok` for incoming orders.
`add` is a raw book insertion that bypasses risk checks and matching.

- IOC executes immediately at the limit or better and cancels any remainder.
- FOK requires enough eligible liquidity at the limit or better to fill the entire order.
  Rejection leaves all orders, their queue positions, and the last trade price unchanged.
- **Self-trade prevention: cancel the resting order.** When both orders have the same
  explicitly supplied `trader_id`, cancel the resting order and keep matching the
  incoming quantity. Missing IDs never imply common ownership. A failed FOK cancels
  nothing, and a trader's own orders never count toward its available liquidity.

Pass `RiskLimits` to `OrderBook` to enable either check. `max_quantity` applies to the
original quantity of every submission. `price_collar_ticks` is the maximum absolute
distance from the last executed trade to an incoming limit, IOC, or FOK price.
The boundary is inclusive. The collar is inactive before the first trade and does
not apply to unpriced market orders. Both limits are disabled unless configured.

On rejection, `SubmitResult::error()` gives the reason. On success, `cancelled_quantity`
refers only to the incoming order; `cancelled_makers` records the resting orders removed
by self-trade prevention.

## Journal and replay
Link `uncross_journal` and use `JournaledOrderBook(path, limits)` for a file-backed
session. It restores an existing journal before accepting new inputs. Use one writer
per file and supply the same `RiskLimits` on restart; configuration is not logged.
The plain `OrderBook` stays in memory and performs no file I/O.

Each successful submission or explicit cancel appends one newline-terminated record.
Rejected requests are omitted. Fills and self-trade cancellations are regenerated by
matching, not recorded as separate inputs. Records are flushed before success returns;
this supports process restarts, not guaranteed durability across power loss.

`replay_journal(path, limits)` reads without appending and returns a fresh `book` and
its ordered `trades`. Compare `book.snapshot()` values for exact price levels, FIFO
positions, remaining quantities, trader IDs, and last trade price. Replay rejects
malformed, incomplete, or no-longer-acceptable records with their line number.
