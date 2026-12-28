"""Differential test: python3 -m refmodel.fuzz --engine build/fuzz_driver"""

import argparse
from collections import Counter
from itertools import zip_longest
from pathlib import Path
from random import Random
import subprocess
import sys
from time import perf_counter

from .model import Order, ReferenceBook, Result


class Divergence(Exception):
    pass


def optional(value: int | None) -> str:
    return "-" if value is None else str(value)


def fields(order: Order) -> str:
    return (f"{order.id} {order.side} {order.price_ticks} {order.quantity} "
            f"{optional(order.trader_id)}")


def outcome(result: Result) -> str:
    if result.rejection:
        return f"R {result.rejection}"
    return f"A {result.resting_quantity} {result.cancelled_quantity}" + executions(result)


def executions(result: Result) -> str:
    text = ""
    for t in result.trades:
        text += f" T {t.maker_id} {t.taker_id} {t.price_ticks} {t.quantity}"
    for maker in result.cancelled_makers:
        text += " X " + fields(maker)
    return text


def snapshot(book: ReferenceBook) -> str:
    last, orders = book.snapshot()
    return f" | {optional(last)} {len(orders)}" + "".join(" " + fields(o) for o in orders)


def generate(seed: int, count: int, book: ReferenceBook, stats: Counter):
    """Yield journal inputs and independent expected outputs, one pair per prefix."""
    rng = Random(seed)
    mid = rng.choice((0, 10_000, 2**53 + 1))
    kinds = ("limit",) * 11 + ("market", "ioc", "fok") * 3
    for _ in range(count):
        # Cancels are additional inputs, not part of the submission count.
        if rng.randrange(5) == 0:
            target = rng.getrandbits(64)
            if book.orders and rng.randrange(4) != 0:
                target = rng.choice(book.orders).id
            cancelled = book.cancel(target)
            stats["cancels"] += 1
            yield f"C {target}", f"C {int(cancelled)}" + snapshot(book)

        # Random IDs keep FIFO distinguishable from sorting by ID.
        order_id = rng.getrandbits(64)
        if book.orders and rng.randrange(20) == 0:
            order_id = rng.choice(book.orders).id
        kind = rng.choice(kinds)
        side = rng.choice("BS")
        trader = rng.choice((None, None, None, 0, 1, 2, 3))
        quantity = rng.randint(1, 12)
        if rng.randrange(5) == 0:
            quantity = rng.choice((0, 1, 31, 32, 33, 2**64 - 1))

        # A narrow random walk creates both crossings and multiple orders at one price.
        mid += rng.choice((-1, 0, 0, 0, 1))
        last = book.last_trade_price
        if last is not None and book.price_collar_ticks is not None:
            mid = max(last - 2, min(mid, last + 2))
        price = mid + rng.randint(-3, 3)
        if last is not None and rng.randrange(8) == 0:
            price = last + rng.choice((-6, -5, 5, 6))
        if rng.randrange(500) == 0:
            price = rng.choice((-(2**63), 2**63 - 1))
        price = max(-(2**63), min(price, 2**63 - 1))
        order = Order(order_id, side, 0 if kind == "market" else price, quantity, trader)
        result = book.submit(kind, order)
        stats["orders"] += 1
        stats["rejections"] += int(result.rejection is not None)
        stats["trades"] += len(result.trades)
        stats["self_cancels"] += len(result.cancelled_makers)
        yield f"{kind[0].upper()} {fields(order)}", outcome(result) + snapshot(book)


def compare(seed, limits, inputs, expected, actual):
    # Equality at every step, including snapshots, makes the first bad prefix minimal
    # even if a later cancel or fill would hide the discrepancy.
    for n, (python, cpp) in enumerate(zip_longest(expected, actual), start=1):
        if python != cpp:
            prefix = "\n".join(inputs[:n])
            raise Divergence(
                f"seed={seed} max_quantity={limits[0]} price_collar_ticks={limits[1]}\n"
                f"Python: {python}\nC++:    {cpp}\n"
                f"Smallest reproducing prefix ({min(n, len(inputs))} inputs):\n{prefix}"
            )


def run_seed(engine: Path, seed: int, orders: int, stats: Counter):
    # Exercise all four combinations of enabled/disabled risk checks.
    book = ReferenceBook(32 if seed & 1 else None, 5 if seed & 2 else None)
    limits = [optional(book.max_quantity), optional(book.price_collar_ticks)]
    # Batch just one seed per process to avoid a pipe round trip for every order.
    inputs, expected = zip(*generate(seed, orders, book, stats))
    process = subprocess.run(
        [engine, *limits], input="\n".join(inputs) + "\n", text=True, stdout=subprocess.PIPE
    )
    compare(seed, limits, inputs, expected, process.stdout.splitlines())
    process.check_returncode()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=Path("build/fuzz_driver"))
    parser.add_argument("--seed", type=int, default=0, help="first seed")
    parser.add_argument("--seeds", type=int, default=4)
    parser.add_argument("--orders", type=int, default=500, help="submissions per seed, excluding cancels")
    args = parser.parse_args()
    if args.seeds < 1 or args.orders < 1:
        parser.error("--seeds and --orders must be positive")

    stats = Counter()
    start = perf_counter()
    try:
        for seed in range(args.seed, args.seed + args.seeds):
            run_seed(args.engine.resolve(), seed, args.orders, stats)
    except Divergence as error:
        print(error, file=sys.stderr)
        return 1
    elapsed = perf_counter() - start
    print(f"seeds={args.seed}..{args.seed + args.seeds - 1} orders={stats['orders']} "
          f"cancels={stats['cancels']} rejections={stats['rejections']} "
          f"trades={stats['trades']} self_cancels={stats['self_cancels']} "
          f"divergences=0 elapsed={elapsed:.3f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
