const TAPE_MAX = 200;
const LOG_MAX = 80;

const els = {
  conn: document.getElementById("conn"),
  seq: document.getElementById("seq"),
  gap: document.getElementById("gap"),
  last: document.getElementById("last"),
  spread: document.getElementById("spread"),
  bid: document.getElementById("bid"),
  ask: document.getElementById("ask"),
  depthBody: document.querySelector("#depth tbody"),
  tapeBody: document.querySelector("#tape tbody"),
  log: document.getElementById("log"),
  form: document.getElementById("order-form"),
  wsUrl: document.getElementById("ws-url"),
  connect: document.getElementById("connect"),
  statsTotal: document.getElementById("stats-total"),
  statsTps: document.getElementById("stats-tps"),
  statsP50: document.getElementById("stats-p50"),
  statsP99: document.getElementById("stats-p99"),
  priceField: document.getElementById("price-field"),
};

let ws = null;
let lastSeq = null;
let gap = false;
let nextId = (Date.now() & 0xfffffff) << 12;
let pendingAck = null;

function fmtPrice(ticks) {
  if (ticks == null) return "—";
  return ticks.toLocaleString("en-US");
}

function logLine(text, cls = "") {
  const line = document.createElement("div");
  line.className = cls;
  line.textContent = text;
  els.log.prepend(line);
  while (els.log.childElementCount > LOG_MAX) {
    els.log.lastChild.remove();
  }
}

function setGap(active, detail = "") {
  gap = active;
  els.gap.textContent = active ? `GAP ${detail}` : "SYNC";
  els.gap.closest(".stat").className = `stat ${active ? "bad" : "ok"}`;
}

function applyMarket(msg) {
  const bid = msg.top?.bid;
  const ask = msg.top?.ask;
  els.last.textContent = fmtPrice(msg.last_trade_price);
  els.bid.textContent = bid ? `${fmtPrice(bid[0])} × ${bid[1]}` : "—";
  els.ask.textContent = ask ? `${fmtPrice(ask[0])} × ${ask[1]}` : "—";
  if (bid && ask) {
    els.spread.textContent = `${ask[0] - bid[0]} ticks`;
  } else {
    els.spread.textContent = "—";
  }

  const rows = [];
  const asks = [...(msg.depth?.asks || [])].reverse();
  for (const [price, qty] of asks) {
    rows.push(`<tr class="ask"><td>${fmtPrice(price)}</td><td>${qty}</td></tr>`);
  }
  const mid = msg.last_trade_price ?? (bid && ask ? Math.round((bid[0] + ask[0]) / 2) : "—");
  rows.push(`<tr class="sep"><td colspan="2">last ${fmtPrice(msg.last_trade_price)} · mid ${fmtPrice(typeof mid === "number" ? mid : null)}</td></tr>`);
  for (const [price, qty] of msg.depth?.bids || []) {
    rows.push(`<tr class="bid"><td>${fmtPrice(price)}</td><td>${qty}</td></tr>`);
  }
  els.depthBody.innerHTML = rows.join("");
}

function appendTrades(seq, trades) {
  if (!trades?.length) return;
  for (const t of trades) {
    const tr = document.createElement("tr");
    tr.innerHTML = `<td>${seq}</td><td>${fmtPrice(t.price_ticks)}</td><td>${t.quantity}</td><td>${t.maker_id}→${t.taker_id}</td>`;
    els.tapeBody.prepend(tr);
  }
  while (els.tapeBody.childElementCount > TAPE_MAX) {
    els.tapeBody.lastChild.remove();
  }
}

function onFeed(msg) {
  if (msg.type === "snapshot") {
    lastSeq = msg.seq;
    setGap(false);
    els.seq.textContent = String(lastSeq);
    applyMarket(msg);
    logLine(`snapshot seq=${msg.seq}`);
    return;
  }
  if (msg.type === "update") {
    if (lastSeq != null && msg.seq !== lastSeq + 1) {
      setGap(true, `expected ${lastSeq + 1} got ${msg.seq}`);
      logLine(`sequence gap: expected ${lastSeq + 1}, got ${msg.seq}`, "reject");
    } else {
      setGap(false);
    }
    lastSeq = msg.seq;
    els.seq.textContent = String(lastSeq);
    applyMarket(msg);
    appendTrades(msg.seq, msg.trades);
    return;
  }
  if (msg.type === "stats") {
    els.statsTotal.textContent = msg.commands_total ?? "—";
    els.statsTps.textContent = msg.throughput_per_sec ?? "—";
    els.statsP50.textContent = msg.dispatch_us_p50 != null ? `${msg.dispatch_us_p50} µs` : "—";
    els.statsP99.textContent = msg.dispatch_us_p99 != null ? `${msg.dispatch_us_p99} µs` : "—";
  }
}

function onPrivate(msg) {
  if (msg.type === "reject") {
    logLine(`reject id=${msg.id} ${msg.action}: ${msg.reason}`, "reject");
    pendingAck = null;
    return;
  }
  if (msg.type === "ack") {
    const rest = msg.resting_quantity ?? 0;
    const cancelled = msg.cancelled_quantity ?? 0;
    logLine(
      `ack id=${msg.id} seq=${msg.seq} rest=${rest} cancelled=${cancelled}`,
      "ack",
    );
    pendingAck = null;
  }
}

function handleMessage(raw) {
  let msg;
  try {
    msg = JSON.parse(raw);
  } catch {
    logLine("invalid JSON from server", "reject");
    return;
  }
  if (msg.type === "ack" || msg.type === "reject") {
    onPrivate(msg);
    return;
  }
  onFeed(msg);
}

function disconnect() {
  if (ws) {
    ws.close();
    ws = null;
  }
  els.conn.textContent = "OFFLINE";
  els.conn.closest(".stat").className = "stat bad";
  els.form.querySelector("button[type=submit]").disabled = true;
}

function connect() {
  disconnect();
  const url = els.wsUrl.value.trim();
  ws = new WebSocket(url);
  els.conn.textContent = "CONNECTING";
  els.conn.closest(".stat").className = "stat warn";
  ws.onopen = () => {
    els.conn.textContent = "LIVE";
    els.conn.closest(".stat").className = "stat ok";
    els.form.querySelector("button[type=submit]").disabled = false;
    logLine(`connected ${url}`);
  };
  ws.onclose = () => {
    els.conn.textContent = "OFFLINE";
    els.conn.closest(".stat").className = "stat bad";
    els.form.querySelector("button[type=submit]").disabled = true;
    logLine("disconnected");
  };
  ws.onerror = () => logLine("websocket error", "reject");
  ws.onmessage = (ev) => handleMessage(ev.data);
}

function resync() {
  logLine("resync: reconnecting for fresh snapshot");
  connect();
}

els.connect.addEventListener("click", connect);
document.getElementById("resync").addEventListener("click", resync);

function syncForm() {
  const type = els.form.order_type.value;
  const isCancel = type === "cancel";
  const needsPrice = type !== "market" && !isCancel;
  els.priceField.hidden = !needsPrice;
  els.form.side.closest("label").hidden = isCancel;
  els.form.quantity.closest("label").hidden = isCancel;
  els.form.trader_id.closest("label").hidden = isCancel;
  els.form.cancel_id.closest("label").hidden = !isCancel;
}

els.form.order_type.addEventListener("change", syncForm);
syncForm();

els.form.addEventListener("submit", (ev) => {
  ev.preventDefault();
  if (!ws || ws.readyState !== WebSocket.OPEN) return;
  const type = els.form.order_type.value;
  const id = nextId++;
  const payload = { type, id };
  if (type === "cancel") {
    payload.id = Number(els.form.cancel_id.value) || id;
  } else {
    payload.side = els.form.side.value;
    payload.quantity = Number(els.form.quantity.value);
    if (type !== "market") {
      payload.price_ticks = Number(els.form.price_ticks.value);
    }
    const trader = els.form.trader_id.value.trim();
    if (trader) payload.trader_id = Number(trader);
  }
  pendingAck = id;
  ws.send(JSON.stringify(payload));
  logLine(`send ${JSON.stringify(payload)}`);
});

const params = new URLSearchParams(location.search);
els.wsUrl.value = params.get("ws") || "ws://127.0.0.1:8765";
connect();