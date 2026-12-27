# Uncross — Simulated Exchange Build Spec + Cursor Rules

Pitch: A simulated exchange with a C++ matching engine, opening auction, and market-maker bots, fuzz-verified against a reference model.
No real money. One symbol done well beats ten done poorly.

## Architecture (the interview answer)
Concurrent ingestion, serialized matching. Orders arrive concurrently into a queue; a single-threaded matching core processes them in sequence, guaranteeing price-time priority and deterministic replay. Never claim "concurrent matching."

- `engine/` C++20 core: order book, matching, auction, journal. No I/O, no threads inside the core.
- `server/` thin WebSocket layer: accepts orders, broadcasts trades/book updates. All concurrency lives here.
- `dashboard/` submit orders, live depth chart, trade tape, latency histogram. No auth, no accounts.
- `refmodel/` slow, obviously-correct Python matching model for fuzzing.
- `bench/` load generator + latency/throughput harness anyone can rerun.

## Core design
- Prices as integer ticks (int64). No floats anywhere in the engine.
- Book: map from price -> FIFO queue of orders per side; unordered_map order_id -> iterator for O(1) cancel.
- Order types v1: limit, market, IOC, FOK, cancel. Nothing else.
- Self-trade prevention: cancel resting order (state the policy in README).
- Pre-trade risk checks: price collar vs last trade, max quantity. Reject with a reason code.
- Journal: append-only log of every accepted input; book must rebuild identically by replay.

## Invariants (test after every step)
1. Book never crossed after matching completes (best bid < best ask, or a side is empty).
2. Quantity conserved: filled + resting + cancelled = submitted, per order.
3. Price-time priority: no later order at same price fills before an earlier one.
4. Determinism: replaying the journal produces byte-identical trade output.
5. Fuzz: C++ engine and Python reference model produce identical trades on the same random order stream.

## Differentiators (build in this order)
1. Reference-model fuzz testing — millions of random orders, identical trades asserted. Your correctness story.
2. Opening auction — collect orders, compute the single uncrossing price maximizing matched volume (tie-break: closest to reference price, then lowest imbalance). State tie-breaks in README.
3. Market-maker bots — 2-3 agents, different spreads/inventory limits, so the dashboard is alive on open and load tests have traffic.

## Milestones (10 sessions, tests green before moving on)
1. Order/book types + add/cancel + unit tests (done Dec 27, 2026)
2. Matching: limit + market, partial fills, price-time priority tests (done Dec 27, 2026)
3. IOC/FOK + risk checks + self-trade prevention
4. Journal + replay determinism test
5. Python reference model + fuzz harness (target: 1M orders, zero divergence)
6. Benchmarks: orders/sec, p50/p99 match latency, bytes per resting order
7. Opening auction + uncrossing tests
8. WebSocket server + bots
9. Dashboard: depth, tape, latency histogram
10. README with architecture diagram, benchmark table, how to rerun everything

Cut for v1: persistence beyond journal, multiple symbols, accounts, portfolio/P&L, fancy order types.

## Numbers your resume bullets need
- Throughput (orders/sec, sustained, with hardware noted)
- p50/p99 match latency (ns or us, measured in-engine)
- Fuzz volume with zero divergence (e.g. 10M orders)
- Replay speed / journal size per order
Do not write a bullet you cannot reproduce from `bench/` on demand.

## Cursor rules (drop into repo as .muserules)
```
- C++20. Prices are int64 ticks; never use floating point in engine/.
- engine/ has no I/O, no threads, no globals. Concurrency lives only in server/.
- Matching is single-threaded and deterministic. Do not parallelize the core.
- Every change ships with a test. Run the full test suite and report pass/fail counts.
- Do not refactor working core logic or delete code without asking first.
- Small increments: one milestone step at a time, never generate the whole engine at once.
- Explain any data-structure choice in one comment: what it optimizes, what it costs.
- If a spec point is ambiguous, ask; do not invent matching rules.
```

## Working rules for you
- Spec first: paste the relevant section into Cursor before asking for code.
- You own matching logic and book structure choices; Cursor does boilerplate, dashboard, test scaffolding.
- If you cannot explain why the book is structured this way, stop and fix that before adding features.
