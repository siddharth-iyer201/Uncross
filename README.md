# Uncross
Simulated stock exchange with a C++20 matching engine. Price-time priority matching for limit, market, IOC, and FOK orders, with pre-trade risk checks and self-trade prevention. 18 unit tests.

## Status

Built: order book with add/cancel, limit and market matching, IOC/FOK with atomic FOK rejection, price-collar and max-quantity risk checks, self-trade prevention (cancel resting).

Planned, in SPEC.md order: order journal and replay, Python reference model with fuzz testing, benchmarks, opening auction, market-maker bots, live dashboard.

Nothing here claims performance numbers yet. Benchmarks land with the harness, and this section gets updated with measured orders/sec and p50/p99 match latency when they do.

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
