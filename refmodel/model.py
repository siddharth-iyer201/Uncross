"""Independent, single-symbol reference book. Prices are integer ticks."""

from dataclasses import dataclass, field
from typing import Literal, NamedTuple


Kind = Literal["limit", "market", "ioc", "fok"]


class Order(NamedTuple):
    id: int
    side: Literal["B", "S"]
    price_ticks: int
    quantity: int
    trader_id: int | None = None


class Trade(NamedTuple):
    maker_id: int
    taker_id: int
    price_ticks: int
    quantity: int


@dataclass
class Result:
    rejection: str | None = None
    trades: list[Trade] = field(default_factory=list)
    resting_quantity: int = 0
    cancelled_quantity: int = 0
    cancelled_makers: list[Order] = field(default_factory=list)


class ReferenceBook:
    def __init__(self, max_quantity: int | None = None, price_collar_ticks: int | None = None):
        self.max_quantity = max_quantity
        self.price_collar_ticks = price_collar_ticks
        self.last_trade_price: int | None = None
        # Arrival order is the only index. Lookups and removal deliberately scan the list.
        self.orders: list[Order] = []

    def snapshot(self) -> tuple[int | None, list[Order]]:
        # Stable sorting preserves FIFO within each price, on both sides.
        return self.last_trade_price, sorted(self.orders, key=lambda o: (o.side, o.price_ticks))

    def cancel(self, order_id: int) -> bool:
        for order in self.orders:
            if order.id == order_id:
                self.orders.remove(order)
                return True
        return False

    def submit(self, kind: Kind, order: Order) -> Result:
        if any(m.id == order.id for m in self.orders):
            return Result("DuplicateId")
        if self.max_quantity is not None and order.quantity > self.max_quantity:
            return Result("MaxQuantityExceeded")
        if (kind != "market" and self.last_trade_price is not None
                and self.price_collar_ticks is not None
                and abs(order.price_ticks - self.last_trade_price) > self.price_collar_ticks):
            return Result("PriceCollarExceeded")

        def crosses(maker: Order) -> bool:
            if maker.side == order.side:
                return False
            if kind == "market":
                return True
            if order.side == "B":
                return maker.price_ticks <= order.price_ticks
            return maker.price_ticks >= order.price_ticks

        def own(maker: Order) -> bool:
            return order.trader_id is not None and maker.trader_id == order.trader_id

        makers = [m for m in self.orders if crosses(m)]
        # Count external liquidity before *any* mutation, including self-trade prevention.
        if kind == "fok" and sum(m.quantity for m in makers if not own(m)) < order.quantity:
            return Result("InsufficientLiquidity")

        makers.sort(key=lambda m: m.price_ticks, reverse=order.side == "S")
        result = Result()
        remaining = order.quantity
        for maker in makers:
            if remaining == 0:
                break
            if own(maker):
                self.orders.remove(maker)
                result.cancelled_makers.append(maker)
                continue

            filled = min(remaining, maker.quantity)
            result.trades.append(Trade(maker.id, order.id, maker.price_ticks, filled))
            self.last_trade_price = maker.price_ticks
            remaining -= filled
            if filled == maker.quantity:
                self.orders.remove(maker)
            else:
                position = self.orders.index(maker)
                self.orders[position] = maker._replace(quantity=maker.quantity - filled)

        if kind == "limit" and remaining:
            self.orders.append(order._replace(quantity=remaining))
            result.resting_quantity = remaining
        else:
            result.cancelled_quantity = remaining
        return result
