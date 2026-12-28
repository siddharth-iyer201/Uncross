"""Two market makers and one noise trader sharing an ordinary WebSocket feed."""

import argparse
import asyncio
from dataclasses import dataclass
from itertools import count
import json
from random import Random
from secrets import randbits
import signal

from websockets.asyncio.client import connect
from websockets.exceptions import ConnectionClosed


TICK_MS = 250


@dataclass
class Maker:
    trader_id: int
    half_spread: int
    clip: int
    limit: int
    inventory: int = 0

    def quote(self, mid, side):
        direction = 1 if side == "buy" else -1
        # Widen with exposure, and move the midpoint away from adding to inventory.
        widening = (abs(self.inventory) + self.clip - 1) // self.clip
        skew = (1 if self.inventory > 0 else -1) * (widening // 2)
        price = mid - skew - direction * (self.half_spread + widening)
        quantity = min(self.clip, self.limit - direction * self.inventory)
        return price, max(0, quantity)


@dataclass
class Ticket:
    maker: Maker | None  # None denotes the noise trader.
    side: str
    remaining: int


class Fleet:
    def __init__(self, ws, initial, seed=42, mid=10_000):
        self.ws = ws
        self.rng = Random(seed)
        self.mid = mid if initial["last_trade_price"] is None else initial["last_trade_price"]
        self.market = initial
        self.makers = [Maker(101, 2, 12, 96), Maker(102, 4, 18, 180)]
        self.ids = count(randbits(31) << 20)
        # Only outstanding orders are tracked; fills arrive on the same feed as other clients'.
        self.live: dict[int, Ticket] = {}

    def observe(self, event):
        if event["seq"] != self.market["seq"] + 1:
            raise RuntimeError("gap in market data")
        self.market = event
        for trade in event["trades"]:
            for order_id in (trade["maker_id"], trade["taker_id"]):
                ticket = self.live.get(order_id)
                if ticket is None:
                    continue
                qty = trade["quantity"]
                if ticket.maker is not None:
                    ticket.maker.inventory += qty if ticket.side == "buy" else -qty
                ticket.remaining -= qty
                if not ticket.remaining:
                    del self.live[order_id]
        for order_id in event["cancelled_makers"]:
            self.live.pop(order_id, None)
        if event["action"] == "cancel":
            self.live.pop(event["id"], None)

    async def request(self, message):
        await self.ws.send(json.dumps(message))
        while True:
            event = json.loads(await self.ws.recv())
            if event["type"] == "stats":
                continue
            if event["type"] == "update":
                self.observe(event)
            elif event.get("id") == message["id"] and event.get("action") == message["type"]:
                return event
            else:
                raise RuntimeError(f"unexpected response: {event}")

    async def place(self, maker, side, quantity, price=None):
        order_id = next(self.ids)
        message = {"type": "market" if price is None else "limit", "id": order_id,
                   "trader_id": maker.trader_id if maker else 103, "side": side, "quantity": quantity}
        if price is not None:
            message["price_ticks"] = price
        self.live[order_id] = Ticket(maker, side, quantity)
        reply = await self.request(message)
        if not reply.get("resting_quantity"):
            self.live.pop(order_id, None)
        if reply["type"] == "reject" and reply["reason"] != "PriceCollarExceeded":
            raise RuntimeError(f"bot order rejected: {reply}")

    async def withdraw(self, maker):
        for order_id, ticket in list(self.live.items()):
            if ticket.maker is maker:
                reply = await self.request({"type": "cancel", "id": order_id})
                if reply["type"] == "reject" and reply["reason"] != "UnknownId":
                    raise RuntimeError(f"cancel rejected: {reply}")
                self.live.pop(order_id, None)

    async def tick(self):
        await self.withdraw(None)
        self.mid += self.rng.choice((-1, 0, 0, 1))
        last = self.market["last_trade_price"]
        if last is not None:
            self.mid = max(last - 20, min(self.mid, last + 20))

        # Refresh one maker at a time so the other can continue supplying liquidity.
        for maker in self.makers:
            await self.withdraw(maker)
            for side in ("buy", "sell"):
                price, quantity = maker.quote(self.mid, side)
                if quantity:
                    await self.place(maker, side, quantity, price)

        side = self.rng.choice(("buy", "sell"))
        price = None if self.rng.randrange(2) else self.mid + self.rng.randint(-6, 6)
        await self.place(None, side, self.rng.randint(1, 4), price)


async def run(args):
    # Finish any in-flight request before cancelling quotes on a normal terminal stop.
    stopping = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stopping.set)
    async with connect(args.url, proxy=None) as ws:
        fleet = Fleet(ws, json.loads(await ws.recv()), args.seed, args.mid)
        try:
            ticks = range(args.ticks) if args.ticks is not None else count()
            for _ in ticks:
                if stopping.is_set():
                    break
                await fleet.tick()
                await asyncio.sleep(TICK_MS / 1000)
        finally:
            for owner in [None, *fleet.makers]:
                await fleet.withdraw(owner)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="ws://127.0.0.1:8765")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--mid", type=int, default=10_000)
    parser.add_argument("--ticks", type=int, help="stop after this many ticks (default: continuous)")
    try:
        asyncio.run(run(parser.parse_args()))
    except (KeyboardInterrupt, ConnectionClosed):
        pass
