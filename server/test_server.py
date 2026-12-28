"""Loopback integration tests against the actual gateway and compiled matcher."""

import asyncio
import json
import os
from pathlib import Path
import signal
import sys
import tempfile
import unittest

from websockets.asyncio.client import connect

from .bots import Fleet, TICK_MS


async def receive(ws):
    while True:
        message = json.loads(await ws.recv())
        if message.get("type") != "stats":
            return message


class Exchange(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        engine = Path(os.environ["UNCROSS_MATCHER"])
        tmp = tempfile.TemporaryDirectory(dir=engine.parent)
        self.addCleanup(tmp.cleanup)
        self.server = await asyncio.create_subprocess_exec(
            sys.executable, "-B", "-m", "server.gateway", "--port", "0", "--engine", engine,
            "--journal", Path(tmp.name) / "test.log", stdout=asyncio.subprocess.PIPE,
        )
        self.addAsyncCleanup(self.stop)
        line = await asyncio.wait_for(self.server.stdout.readline(), 10)
        self.url = line.decode().strip()
        self.assertTrue(self.url.startswith("ws://127.0.0.1:"))

    async def stop(self):
        if self.server.returncode is None:
            self.server.send_signal(signal.SIGINT)
            await asyncio.wait_for(self.server.wait(), 5)
        self.assertEqual(self.server.returncode, 0)

    async def accepted(self, ws, **order):
        await ws.send(json.dumps(order))
        update = await receive(ws)
        self.assertEqual(update["type"], "update", update)
        ack = await receive(ws)
        self.assertEqual((ack["type"], ack["id"], ack["seq"]), ("ack", order["id"], update["seq"]))
        return update, ack

    async def test_roundtrip(self):
        async with connect(self.url, proxy=None) as ws:
            initial = await receive(ws)
            self.assertEqual((initial["type"], initial["seq"]), ("snapshot", 0))
            self.assertEqual(initial["top"], {"bid": None, "ask": None})
            await ws.send("not JSON")
            self.assertEqual((await receive(ws))["reason"], "InvalidRequest")
            await ws.send('{"type":"market","side":"buy","quantity":1001,"id":1}')
            self.assertEqual((await receive(ws))["reason"], "MaxQuantityExceeded")

            for i, price in enumerate([101, 100, 100], start=1):
                update, _ = await self.accepted(ws, type="limit", id=i, side="sell",
                                                price_ticks=price, quantity=5, trader_id=1)
                self.assertEqual(update["seq"], i)
            self.assertEqual(update["depth"]["asks"], [[100, 10], [101, 5]])
            async with connect(self.url, proxy=None) as observer:
                baseline = await receive(observer)
                self.assertEqual(baseline["seq"], 3)
                self.assertEqual(baseline["depth"], update["depth"])
                update, ack = await self.accepted(ws, type="market", id=4, side="buy", quantity=7)
                self.assertEqual(await receive(observer), update)
                self.assertEqual(update["seq"], 4)
                self.assertEqual(update["trades"], [
                    {"maker_id": 2, "taker_id": 4, "price_ticks": 100, "quantity": 5},
                    {"maker_id": 3, "taker_id": 4, "price_ticks": 100, "quantity": 2},
                ])
                self.assertEqual(update["top"]["ask"], [100, 3])
                self.assertEqual(update["last_trade_price"], 100)
                self.assertEqual(ack["resting_quantity"], 0)
                await ws.send('{"type":"limit","id":5,"side":"buy","price_ticks":201,"quantity":1}')
                self.assertEqual((await receive(ws))["reason"], "PriceCollarExceeded")
                await ws.send('{"type":"cancel","id":2}')
                self.assertEqual((await receive(ws))["reason"], "UnknownId")
                update, _ = await self.accepted(ws, type="cancel", id=3)
                self.assertEqual(await receive(observer), update)
                self.assertEqual(update["seq"], 5)
                self.assertEqual(update["top"]["ask"], [101, 5])
                await ws.send('{"type":"fok","id":6,"side":"buy","price_ticks":101,"quantity":6}')
                self.assertEqual((await receive(ws))["reason"], "InsufficientLiquidity")
                update, ack = await self.accepted(ws, type="ioc", id=7, side="buy",
                                                  price_ticks=101, quantity=6)
                self.assertEqual(ack["cancelled_quantity"], 1)
                self.assertEqual(update["depth"], {"bids": [], "asks": []})

    async def test_sequence(self):
        count = 1000

        async def publish(side, offset):
            async with connect(self.url, proxy=None) as ws:
                seq = (await receive(ws))["seq"]
                for start in range(0, count, 50):
                    for i in range(start, start + 50):
                        await ws.send(json.dumps({"type": "limit", "id": offset + i,
                                                  "side": side, "price_ticks": 100, "quantity": 1}))
                    acks = 0
                    while acks < 50:
                        event = await receive(ws)
                        if event["type"] == "update":
                            seq += 1
                        else:
                            self.assertEqual(event["type"], "ack")
                            acks += 1
                        self.assertEqual(event["seq"], seq)
                # Keep draining the other publisher's final burst through the same end point.
                while seq < 2 * count:
                    event = await receive(ws)
                    seq += 1
                    self.assertEqual((event["type"], event["seq"]), ("update", seq))

        async def observe(ws):
            events = [await receive(ws) for _ in range(2 * count)]
            self.assertEqual([e["seq"] for e in events], list(range(1, 2 * count + 1)))
            self.assertEqual(sum(len(e["trades"]) for e in events), count)
            self.assertEqual(events[-1]["top"], {"bid": None, "ask": None})
            return events

        async with (connect(self.url, proxy=None) as a, connect(self.url, proxy=None) as b,
                    connect(self.url, proxy=None, max_queue=1, close_timeout=0.1) as slow):
            self.assertEqual(await receive(a), await receive(b))
            # This client stops reading after its snapshot. Other peers must still finish.
            self.assertEqual((await receive(slow))["seq"], 0)
            first, second, *_ = await asyncio.gather(
                observe(a), observe(b), publish("buy", 1), publish("sell", count + 1))
            self.assertEqual(first, second)

    async def test_bots(self):
        updates = []

        class RecordingFleet(Fleet):
            def observe(self, event):
                super().observe(event)
                updates.append(event)

        async with connect(self.url, proxy=None) as ws:
            fleet = RecordingFleet(ws, await receive(ws))
            mids = set()
            exposure = set()
            for _ in range(60_000 // TICK_MS):  # Same tick as the CLI, no wall-clock sleeps.
                await fleet.tick()
                mids.add(fleet.mid)
                for maker in fleet.makers:
                    self.assertLessEqual(abs(maker.inventory), maker.limit)
                    if maker.inventory:
                        exposure.add(maker.trader_id)
                        bid, _ = maker.quote(fleet.mid, "buy")
                        ask, _ = maker.quote(fleet.mid, "sell")
                        self.assertGreater(ask - bid, 2 * maker.half_spread)
            self.assertEqual(exposure, {101, 102})
            self.assertGreater(len(mids), 1)
            self.assertTrue(any(e["action"] == "market" for e in updates))
            self.assertTrue(any(e["action"] == "limit" and e["trades"] for e in updates))
            # From the first complete quote pair, check every broadcast, not just tick ends.
            for event in updates[1:]:
                top = event["top"]
                self.assertTrue(top["bid"] and top["ask"], event)
                self.assertLess(top["bid"][0], top["ask"][0])
