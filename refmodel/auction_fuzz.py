"""Check opening auctions against exhaustive integer-tick price discovery."""

import argparse
from pathlib import Path
from random import Random
import subprocess

from .fuzz import Divergence, compare, executions, fields, optional, snapshot
from .model import Order, ReferenceBook, Result, Trade


def prevent_self_trades(orders: list[Order]) -> list[Order]:
    """Find cancelled remainders by rescanning the small book for each next pair."""
    left = [o.quantity for o in orders]
    cancelled = []
    while True:
        bids = [i for i, o in enumerate(orders) if left[i] and o.side == "B"]
        asks = [i for i, o in enumerate(orders) if left[i] and o.side == "S"]
        if not bids or not asks:
            break
        b = max(bids, key=lambda i: orders[i].price_ticks)
        a = min(asks, key=lambda i: orders[i].price_ticks)
        if orders[b].price_ticks < orders[a].price_ticks:
            break
        if orders[b].trader_id is not None and orders[b].trader_id == orders[a].trader_id:
            older = min(b, a)
            cancelled.append(orders[older]._replace(quantity=left[older]))
            left[older] = 0
        else:
            fill = min(left[b], left[a])
            left[b] -= fill
            left[a] -= fill
    return cancelled


def brute_force(book: ReferenceBook, reference: int | None) -> tuple[int | None, Result]:
    if reference is None:
        reference = book.last_trade_price
    orders = book.orders
    result = Result(cancelled_makers=prevent_self_trades(orders))
    removed = {o.id: o.quantity for o in result.cancelled_makers}
    qty = [o.quantity - removed.get(o.id, 0) for o in orders]
    prices = [o.price_ticks for o in orders]
    winner = None
    if prices:
        for tick in range(min(prices), max(prices) + 1):
            buy = sum(q for q, o in zip(qty, orders) if o.side == "B" and o.price_ticks >= tick)
            sell = sum(q for q, o in zip(qty, orders) if o.side == "S" and o.price_ticks <= tick)
            volume = min(buy, sell)
            distance = 0 if reference is None else abs(tick - reference)
            score = (-volume, abs(buy - sell), distance, tick)
            if volume and (winner is None or score < winner):
                winner = score

    price = None
    if winner is not None:
        price = winner[-1]
        # Allocate independently at the winning price, retaining arrival indices as FIFO keys.
        bids = sorted((-o.price_ticks, i) for i, o in enumerate(orders)
                      if qty[i] and o.side == "B" and o.price_ticks >= price)
        asks = sorted((o.price_ticks, i) for i, o in enumerate(orders)
                      if qty[i] and o.side == "S" and o.price_ticks <= price)
        while bids and asks:
            b, a = bids[0][1], asks[0][1]
            maker, taker = orders[min(b, a)], orders[max(b, a)]
            fill = min(qty[b], qty[a])
            result.trades.append(Trade(maker.id, taker.id, price, fill))
            qty[b] -= fill
            qty[a] -= fill
            if not qty[b]:
                bids.pop(0)
            if not qty[a]:
                asks.pop(0)
        book.last_trade_price = price
    book.orders = [o._replace(quantity=q) for o, q in zip(orders, qty) if q]
    return price, result


def cases(seed: int, count: int):
    rng = Random(seed)
    book = ReferenceBook()
    for _ in range(count):
        yield "B", "B" + snapshot(book)
        for order_id in rng.sample(range(100), rng.randrange(15)):
            order = Order(order_id, rng.choice("BS"), rng.randint(-5, 5),
                          rng.choice((0, 1, 2, 3, 8, 2**64 - 1)),
                          rng.choice((None, None, 0, 1, 2)))
            if order.quantity:
                book.orders.append(order)
            yield "L " + fields(order), f"A {order.quantity} 0" + snapshot(book)
        if book.orders and rng.randrange(4) == 0:
            target = rng.choice(book.orders).id
            book.cancel(target)
            yield f"C {target}", "C 1" + snapshot(book)
        reference = rng.choice((None, rng.randint(-7, 7)))
        price, result = brute_force(book, reference)
        yield f"U {optional(reference)}", f"U {optional(price)}" + executions(result) + snapshot(book)
        # Keep the last trade for the next auction's reference, but clear its resting orders.
        for order in book.orders.copy():
            book.cancel(order.id)
            yield f"C {order.id}", "C 1" + snapshot(book)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--seeds", type=int, default=4)
    parser.add_argument("--books", type=int, default=250, help="books per seed")
    args = parser.parse_args()
    if args.seeds < 1 or args.books < 1:
        parser.error("--seeds and --books must be positive")
    for seed in range(args.seeds):
        inputs, expected = zip(*cases(seed, args.books))
        process = subprocess.run([args.engine.resolve(), "-", "-"], text=True,
                                 input="\n".join(inputs) + "\n", stdout=subprocess.PIPE)
        try:
            compare(seed, ["-", "-"], inputs, expected, process.stdout.splitlines())
        except Divergence as error:
            raise SystemExit(str(error)) from None
        process.check_returncode()
    print(f"seeds=0..{args.seeds - 1} auctions={args.seeds * args.books} divergences=0")


if __name__ == "__main__":
    main()
