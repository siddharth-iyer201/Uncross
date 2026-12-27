# Uncross
Simulated stock exchange with a high-performance C++ matching engine, opening auction, and market-maker bots, fuzz-verified against a reference model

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
