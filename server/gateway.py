"""Async WebSocket ingress and fan-out for a single, serialized C++ matcher."""

import argparse
import asyncio
import json
import time
from pathlib import Path

from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed


MAX_INT = 2**53 - 1  # Preserve integer IDs and ticks in browser JSON clients.
TAGS = {"limit": "L", "market": "M", "ioc": "I", "fok": "F"}


def integer(value, minimum=0):
    if type(value) is not int or not minimum <= value <= MAX_INT:
        raise ValueError("invalid integer")
    return value


def command(request):
    """Only validated numbers and fixed tags can enter the worker's line protocol."""
    if not isinstance(request, dict):
        raise ValueError("object required")
    action = request["type"]
    order_id = integer(request["id"])
    if action == "cancel":
        return f"C {order_id}"
    tag = TAGS[action]
    side = {"buy": "B", "sell": "S"}[request["side"]]
    quantity = integer(request["quantity"], 1)
    price = 0 if action == "market" else integer(request["price_ticks"], -MAX_INT)
    trader = request.get("trader_id")
    trader = "-" if trader is None else integer(trader)
    return f"{tag} {order_id} {side} {price} {quantity} {trader}"


def state(result):
    depth = result["depth"]
    return {
        "depth": depth,
        "top": {"bid": next(iter(depth["bids"]), None), "ask": next(iter(depth["asks"]), None)},
        "last_trade_price": result["last_trade_price"],
    }


async def read_result(worker):
    line = await worker.stdout.readline()
    if not line:
        raise RuntimeError("matching worker exited")
    return json.loads(line)


class Stats:
    """Gateway-side dispatch latency and throughput; matching stays in the C++ worker."""

    def __init__(self):
        self.commands_total = 0
        self._window = 0
        self._window_start = time.monotonic()
        self._latencies: list[float] = []

    def record(self, seconds: float) -> None:
        self.commands_total += 1
        self._window += 1
        self._latencies.append(seconds)
        if len(self._latencies) > 2_000:
            self._latencies.pop(0)

    def snapshot(self) -> dict:
        now = time.monotonic()
        elapsed = now - self._window_start
        throughput = self._window / elapsed if elapsed > 0 else 0.0
        self._window = 0
        self._window_start = now
        latencies = sorted(self._latencies)
        p50_us = p99_us = None
        if latencies:
            p50_us = round(latencies[len(latencies) // 2] * 1e6)
            p99_us = round(latencies[int(len(latencies) * 0.99)] * 1e6)
        return {
            "commands_total": self.commands_total,
            "throughput_per_sec": round(throughput, 1),
            "dispatch_us_p50": p50_us,
            "dispatch_us_p99": p99_us,
        }


class Gateway:
    def __init__(self, worker, initial):
        self.worker = worker
        self.seq = 0
        self.state = state(initial)
        self.stats = Stats()
        # One bounded FIFO establishes input order and backpressures producers, not matching.
        self.inbox = asyncio.Queue(maxsize=1024)
        self.clients = {}
        self.closing = set()

    def offer(self, ws, message):
        queue = self.clients.get(ws)
        if queue is None:
            return
        try:
            queue.put_nowait(message)
        except asyncio.QueueFull:
            # Never drop an update and continue on a gapped feed, or wait for a slow socket.
            del self.clients[ws]
            task = asyncio.create_task(ws.close(1013, "Slow consumer; reconnect for a snapshot"))
            self.closing.add(task)
            task.add_done_callback(self.closing.discard)

    async def send(self, ws, queue):
        while True:
            await ws.send(await queue.get())

    async def client(self, ws):
        # Register and enqueue the baseline without yielding to publication.
        queue = asyncio.Queue(maxsize=512)
        self.clients[ws] = queue
        self.offer(ws, json.dumps({"type": "snapshot", "seq": self.seq, **self.state}))
        writer = asyncio.create_task(self.send(ws, queue))
        try:
            async for raw in ws:
                if ws not in self.clients:
                    break
                try:
                    request = json.loads(raw)
                    line = command(request)
                except (KeyError, TypeError, ValueError, RecursionError):
                    self.offer(ws, json.dumps({"type": "reject", "reason": "InvalidRequest"}))
                    continue
                await self.inbox.put((ws, request, line))
        except ConnectionClosed:
            pass
        finally:
            self.clients.pop(ws, None)
            writer.cancel()
            await asyncio.gather(writer, return_exceptions=True)

    def broadcast_stats(self) -> None:
        payload = json.dumps({"type": "stats", **self.stats.snapshot()})
        for ws in tuple(self.clients):
            self.offer(ws, payload)

    async def publish_stats(self, interval: float) -> None:
        while True:
            await asyncio.sleep(interval)
            if self.clients:
                self.broadcast_stats()

    async def dispatch(self):
        # Exactly one outstanding command. This loop never awaits a client read or write.
        while True:
            origin, request, line = await self.inbox.get()
            started = time.monotonic()
            self.worker.stdin.write((line + "\n").encode("ascii"))
            await self.worker.stdin.drain()
            result = await read_result(self.worker)
            self.stats.record(time.monotonic() - started)
            identity = {"id": request["id"], "action": request["type"]}
            if "reject" in result:
                self.offer(origin, json.dumps({"type": "reject", **identity, "reason": result["reject"]}))
                continue

            self.seq += 1
            self.state = state(result)
            update = json.dumps({
                "type": "update", "seq": self.seq, **identity, **self.state,
                "trades": result["trades"], "cancelled_makers": result["cancelled_makers"],
            })
            for ws in tuple(self.clients):
                self.offer(ws, update)
            self.offer(origin, json.dumps({
                "type": "ack", "seq": self.seq, **identity,
                "resting_quantity": result["resting_quantity"],
                "cancelled_quantity": result["cancelled_quantity"],
            }))


async def run(args):
    worker = await asyncio.create_subprocess_exec(
        args.engine.resolve(), args.journal, str(args.max_quantity), str(args.collar_ticks),
        str(args.depth), stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
        limit=8 * 1024 * 1024,
    )
    try:
        gateway = Gateway(worker, await read_result(worker))
        async with serve(gateway.client, args.host, args.port, max_size=4096,
                         compression=None, close_timeout=1) as listener:
            port = listener.sockets[0].getsockname()[1]
            print(f"ws://{args.host}:{port}", flush=True)
            stats_task = None
            if args.stats_interval > 0:
                stats_task = asyncio.create_task(gateway.publish_stats(args.stats_interval))
            try:
                await gateway.dispatch()
            finally:
                if stats_task is not None:
                    stats_task.cancel()
                    await asyncio.gather(stats_task, return_exceptions=True)
    finally:
        worker.stdin.close()
        await worker.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=Path("build/uncross_matcher"))
    parser.add_argument("--journal", type=Path, default=Path("uncross-server.log"))
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--max-quantity", type=int, default=1000)
    parser.add_argument("--collar-ticks", type=int, default=100)
    parser.add_argument("--depth", type=int, default=10)
    parser.add_argument("--stats-interval", type=float, default=1.0,
                        help="seconds between stats broadcasts (0 disables)")
    args = parser.parse_args()
    if not (1 <= args.max_quantity <= 10_000 and 0 <= args.collar_ticks <= MAX_INT
            and 1 <= args.depth <= 100 and 0 <= args.port <= 65535):
        parser.error("invalid risk limit, depth, or port")
    try:
        asyncio.run(run(args))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
