# KESTREL — Real-Time Crypto Perps + US Options Trading System

KESTREL is a from-scratch, single-process C trading system for two sleeves:

| Sleeve | Market data | Execution | Instruments |
|---|---|---|---|
| **Crypto** | Kraken Derivatives public WebSocket (`wss://uws.kraken.com/v2/public`) | In-memory perp paper ledger (fee + slippage modeled) | `PF_XBTUSD`, `PF_ETHUSD`, `PF_SOLUSD` |
| **Options** | Alpaca IEX stock stream + Alpaca options MessagePack stream (`indicative` feed) + REST snapshots/chain/clock | Alpaca **paper** account (marketable limit orders) | SPY / QQQ near-ATM calls & puts |

> **Disclosure:** this is a paper/simulated system. Profitability is the optimization target, never a guarantee. Simulated/paper results do not predict live results. Crypto uses an internal paper ledger against live Kraken data (no Kraken API keys were supplied). Options execute on the supplied Alpaca paper account using the indicative options feed because the key has no OPRA entitlement.

---

## Quick start

```bash
./scripts/start.sh          # starts Postgres, builds if needed, launches engine
open http://127.0.0.1:8787/ # dashboard
tail -f logs/kestrel.log    # engine log
./scripts/stop.sh           # stop engine
./scripts/stop.sh --all     # stop engine + local Postgres
./build/kestrel --selftest  # offline strategy/JSON/msgpack/cost tests
```

- Local Postgres: `postgresql://leiliu@127.0.0.1:55432/open_code_trade` (project cluster in `.pgdata`, trust auth, `LC_ALL=C` required on macOS).
- Config/secrets live in `.env` (gitignored); see `.env.example`. Never commit `.env`.
- `scripts/start_db.sh` bootstraps a missing cluster, creates the database, and applies `sql/schema.sql` idempotently.

---

## Architecture

```
                      ┌──────────────────────────── KESTREL (single C process) ───────────────────────────┐
Kraken WS ───────────▶│ feeds thread: WS/REST clients → parse → update market state under engine mutex     │
Alpaca IEX/options WS │                                                                                    │
Alpaca REST chain/clock                                                                                     │
                      │ hot path (per tick, in-memory, no blocking I/O):                                   │
                      │   indicator update → composite score → regime → strategy/risk/exec agents → ledger │
                      │                                                                                    │
                      │ async: Alpaca options order worker  (entry/exit limit orders, fill polling)        │
                      │ async: AI reflection thread         (OpenCode CLI → DeepSeek V4.1 Flash Free)       │
                      │ async: Postgres writer              (trades, orders, signals, alerts, samples, …)   │
                      │ HTTP server on 127.0.0.1:8787       (dashboard + JSON API)                         │
                      └────────────────────────────────────────────────────────────────────────────────────┘
```

- **Language/runtime:** C11, libpq, libssl/libcrypto, pthreads, libm; zero runtime dependencies for the web dashboard (vanilla JS + canvas).
- **Hot path:** market data callbacks parse and evaluate under one engine mutex with no network, DB, AI, or logging I/O in the decision loop. Measured in-memory engine latency is exposed on the dashboard (EMA and max, typically tens of microseconds).
- **Asynchrony:** Postgres writes are queued to a DB writer thread; option order submission/fill polling runs on an execution worker; AI reflections run on a dedicated worker so LLM latency never blocks trading.
- **Persistence:** policies (JSONB) are saved on every update and reloaded on restart; trades, orders, signals, alerts, reflections, agent memory/runs, equity snapshots, market samples and option contracts are stored in Postgres.

### Source map

| File | Responsibility |
|---|---|
| `src/main.c` | Wiring, signal handling, CLI (`--selftest`, `--version`, `--help`) |
| `src/config.c/.h` | `.env`/environment config loader |
| `src/engine.c/.h` | Crypto paper ledger, options evaluation/order state machine, risk/drawdown/daily halts, async execution worker, AI guardrail application, periodic sampling |
| `src/strategy.c/.h` | Five invented indicators/policies, adaptive thresholds, cost/edge math, gradient learning, UCB bandit, regime adjustments, policy JSON persist/load |
| `src/agents.c/.h` | 7 deterministic agents + 2 AI agents with skills/tools/knowledge/memory, attribution, latency |
| `src/ai.c/.h` | OpenCode CLI fork/exec, NDJSON text extraction, JSON proposal parsing, bounded apply, scheduling |
| `src/feeds.c/.h` | Kraken derivatives ticker WS, Alpaca IEX JSON WS, Alpaca options MessagePack WS, REST clock/account/snapshot/option chain manager |
| `src/db.c/.h`, `sql/schema.sql` | Async Postgres writer, schema bootstrap, persistence |
| `src/server.c/.h`, `web/` | Localhost dashboard HTTP server + JSON API + frontend |
| `src/json.c`, `src/ws.c`, `src/http.c`, `src/util.c` | JSON/msgpack parser-builder, WebSocket client (TLS), HTTP client/server helpers |

---

## Invented indicators & decision policies

Each asset has a **separate invented indicator and decision policy** (not generic copies):

| Asset | Strategy / Indicator | Idea |
|---|---|---|
| **BTC** | **PCM — Pulse Cascade Momentum** | Three-horizon microprice cascade (fast/medium/slow EMAs) + order-flow/microprice + range breakout + funding carry + exhaustion guard. |
| **ETH** | **FCO — Flow Compression Oscillator** | Volatility compression/expansion regime: pays for expansion when flow builds inside compression; mean-reversion/carry otherwise. |
| **SOL** | **VSL — Velocity Shock Ladder** | Shock ladder across fast/medium/slow windows normalized by per-second volatility + intensity bursts + exhaustion damping. |
| **SPY** | **GPD — Gamma Pin Drift** | Slow drift + VWAP pinning from the IEX underlying stream; chooses near-ATM call/put and requires expected premium dollars to beat spread + fees + theta. |
| **QQQ** | **NTC — Nasdaq Thrust Convexity** | Faster thrust/acceleration model with breakout location, flow and acceleration; near-ATM calls/puts for convexity. |

Scores are `tanh`-compressed to `[-1, 1]`. Crypto uses a slower, fee-aware horizon (fast/medium/slow taus ~20s/120s/480s for BTC) so it trades multi-minute momentum rather than sub-second noise that cannot cover the 11 bps round-trip cost. An established-regime trend filter blocks counter-trend entries.

### Cost-aware edge gate (non-bypassable)

- **Crypto:** fee 5.0 bps/side + slippage 0.5 bps/side → **11 bps round-trip**. Entry requires

  `|score| × expected_move_bps ≥ 1.05..1.8 × round_trip_cost_bps`

  (per-asset cost multiple). In addition, a hard floor on the effective threshold is imposed from the cost gate, so threshold relaxation can never cross into negative-edge trading.
- **Options:** expected premium move = underlying expected move mapped through the contract delta/gamma minus one-session theta drag; entry requires

  `option_edge_bps ≥ cost_mult × (round-trip spread + per-side fees/slippage converted to bps)`

  with `1`–`2` contracts per position depending on the risk arm.

### Avoiding zero-trade paralysis

When a strategy is idle, its effective threshold decays toward a **probe floor** (still bounded below by the cost gate). A probe trade uses smaller size (`0.45×`) to collect evidence and let the learning loop adapt. This keeps the system sampling without abandoning cost discipline.

### Exits

- **Crypto:** adaptive ATR-style stop/target (minimum 18/32 bps for BTC, larger for ETH/SOL), trailing stop after 45% of target distance, a minimum holding period before signal-reversal exits (`min_hold_s`), maximum hold time, and post-exit cooldown to prevent fee churn. Exits are never blocked by the profit gate.
- **Options:** long-premium positions with stop, take-profit, trailing stop, time stop and signal-reversal exit; exits are routed through the Alpaca paper order worker only while the US market is open.

---

## Agents

Ten agents expose **skills, tools, knowledge references and memory**:

**Deterministic (in-process, per tick / per event):**
`det-BTC-PCM`, `det-ETH-FCO`, `det-SOL-VSL`, `det-SPY-GPD`, `det-QQQ-NTC` (the five strategy agents), plus `det-RISK`, `det-EXEC`, and `det-META` (portfolio risk, execution, and meta/learning observers).

**AI (DeepSeek V4.1 Flash Free via local OpenCode CLI):**
- `ai-DEEPSEEK-STRATEGIST` — reviews live state, open positions, recent trades, policies and memories; proposes bounded threshold/weight changes and lessons.
- `ai-DEEPSEEK-RISK` — reviews equity, drawdown, exposure, halt state and volatility; proposes risk-multiplier changes within `[0.40, 1.50]` and risk notes.

AI output is parsed as JSON and clamped by deterministic guardrails (threshold deltas ±0.03, weights bounded `[0, 2.5]` with per-review clamp ±0.15, cost gate and circuit breakers sovereign and non-bypassable). Reflections, proposals, applied changes and errors are stored in `ai_reflections`, pushed into agent memory, and surfaced as alerts. Manual triggers are available in the dashboard (`Run Strategist Review`, `Run Risk Review`) and via `POST /api/ai/reflect` / `POST /api/ai/risk`.

---

## Self-improvement loop

1. **Trade-by-trade learning:** every closed trade applies a bounded gradient step to strategy component weights, updates `ema_expectancy`, tightens/relaxes the base threshold depending on net expectancy, and nudges a per-regime threshold offset.
2. **UCB bandit:** selects risk posture arms (probe / standard / conviction) using reward means and exploration bonuses.
3. **Probe decay:** effective threshold relaxes with inactivity toward a cost-bounded probe floor.
4. **AI reflection:** scheduled strategist/risk reviews (and manual triggers) use live performance, costs, regimes and memory to propose bounded updates and durable lessons.
5. **Persistence:** policies and learning state survive restarts via Postgres; the in-memory `risk_multiplier` resets to `1.00` on each process start.

---

## Risk controls

- Isolated sleeves with $100,000 paper equity each (matching the Alpaca paper account equity; total initial dashboard equity $200,000).
- Crypto max exposure 30% of crypto equity; options max premium 6% of options equity.
- Daily loss limit 4%; max drawdown halt 10% (latched until recovery logic).
- Per-position stops, trailing stops, max hold times, cooldowns, min/max contracts.
- `risk_multiplier` applied to crypto target notional and options sizing (clamped `[0.40, 1.50]`).
- Deterministic risk/circuit breakers cannot be overridden by AI.

---

## Data feeds & venue details

- **Kraken Derivatives:** unified public WS `wss://uws.kraken.com/v2/public` with `params.asset_class="derivatives"`; ticker subscriptions for `PF_XBTUSD`, `PF_ETHUSD`, `PF_SOLUSD` (no `trades` channel on derivatives). Ticks include bid/ask/last/mark/sizes/volume/funding.
- **Alpaca IEX stocks:** `wss://stream.data.alpaca.markets/v2/iex` JSON WebSocket for SPY/QQQ trades/quotes.
- **Alpaca options:** key lacks OPRA entitlement, so the system uses `wss://stream.data.alpaca.markets/v1beta1/indicative` with **MessagePack** client auth/subscribe frames and MessagePack server arrays, plus REST snapshots (`feed=indicative`) and `/v2/options/contracts` chain discovery. If you obtain OPRA entitlement, set `ALPACA_OPTIONS_WS_URL=.../v1beta1/opra` and `ALPACA_OPTIONS_FEED=opra`. For 0DTE (`OPTION_TARGET_DTE=0`), the indicative snapshot omits greeks/IV for same-day contracts, so the chain manager synthesizes zero-rate Black-Scholes delta/gamma/theta/IV from realized volatility and time to session close; only today's expiration is eligible and contracts are cleared when no 0DTE chain exists.
- **Market hours:** options entries/exits wait for `clock.is_open`; stale quotes are rejected. Crypto trades 24/7.

---

## Dashboard (`http://127.0.0.1:8787/`)

Tabs: **Overview**, **Crypto**, **Options**, **Agents**, **Trades**, **Intelligence**, **Auto-Tune**, **Lottery**, **System & Alerts**.

- Top bar: mode, market open/closed, risk multiplier/halt, AI status, DB connectivity, uptime, total equity/P&L, alert bell with unread count, live connection indicator.
- Ticker strip with live prices, scores and open positions (click to jump to sleeve).
- **Overview:** KPIs, equity curve (total/crypto/options % from initial), sleeve panels, open positions, strategy radar (score vs effective threshold, edge, regime, block reason), AI panel, recent alerts, recent closed trades.
- **Crypto:** per-asset cards with invented indicator description, score gauge vs effective threshold, block/status reason, regime, edge vs cost gate, spread, volatility, stop/target, min hold/exit threshold, bid/ask, latency, policy weights, component bars, position box, price sparkline.
- **Options:** Alpaca account/feed/status banner, SPY/QQQ cards with spot, option edge vs cost gate, near-ATM call/put contract chain (strikes, bids/asks, greeks, IV, OI, quote source/age), position/order status.
- **Lottery:** three game-specific deterministic prediction sets for **Mega Millions** (GreedyMaxCover4-H over high field), **Powerball** (draw-date Kronecker sequence over Z/69 × Z/26 with popularity filters), and **SuperLotto Plus** (53-ticket wheel-first C(10,5,4) covering design), with draw date, cost, outcomes, odds, break-even jackpot and algorithm explanation. Draws are independent uniform random; no predictor can improve 1/N probability.
- **Agents:** AI banner with manual review buttons, roster cards showing skills/tools/knowledge, per-agent stats (decisions/trades/win rate/P&L or reflections/proposals/applied), attribution, last runs, summaries and memory.
- **Trades:** filters (all/crypto/options/wins/losses/probes), full closed-trade table (net of fees, return, exit reason, entry→exit score, trade ID) and signal/decision log.
- **Intelligence:** AI reflection log with applied changes, agent memory feed, guardrail/learning explanation, seeded knowledge base.
- **System & Alerts:** feed connectivity/message counts/reconnects/errors, risk/market state, costs & latency telemetry, alert center with mark-all-read, runtime/disclosure facts.
- Alert drawer (bell button) and toasts for actions; frontend polls `/api/state` every 1.5 s and `/api/health` every 15 s.

### HTTP API

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/state` | Full dashboard snapshot (risk, sleeves, assets, strategies, agents, trades, signals, reflections, knowledge, alerts, feeds, lottery, equity curve) |
| GET | `/api/lottery` | Cached deterministic lottery reference predictions and disclaimer |
| GET | `/api/health` | Liveness, DB connected, market open, AI busy |
| POST | `/api/ai/reflect` | Queue strategist AI reflection |
| POST | `/api/ai/risk` | Queue risk-critic AI reflection |
| POST | `/api/alerts/ack` | Acknowledge alerts (all, or by `id`/`seq`) |
| GET | `/`, `/style.css`, `/app.js` | Dashboard static assets |

---

## Postgres

Schema in `sql/schema.sql` creates: `system_state`, `policies`, `trades`, `orders`, `signals`, `agent_runs`, `agent_memory`, `knowledge` (seeded with 12 domain articles, idempotent upsert), `ai_reflections`, `alerts`, `equity_snapshots`, `market_samples`, `agent_performance`, `option_contracts`.

Quick checks:

```bash
psql -h 127.0.0.1 -p 55432 -U leiliu -d open_code_trade -c \
  "select asset,side,round(pnl_net::numeric,2) net,exit_reason from trades order by exit_ts desc limit 10;"
psql -h 127.0.0.1 -p 55432 -U leiliu -d open_code_trade -c \
  "select id,agent,applied,left(response::text,160) from ai_reflections order by id desc limit 5;"
```

---

## Configuration (`.env`)

See `.env.example` for the full annotated list. Key settings:

- `DASHBOARD_BIND=127.0.0.1`, `DASHBOARD_PORT=8787`, `DATABASE_URL=...`
- `TRADING_MODE=paper`, `OPTIONS_EXECUTION=alpaca` (or `sim` for simulated option fills when no keys/desired)
- `CRYPTO_INITIAL_EQUITY=100000`, `OPTIONS_INITIAL_EQUITY=100000`
- `KRAKEN_WS_URL`, `KRAKEN_SYMBOL_BTC/ETH/SOL`
- `CRYPTO_FEE_BPS=5.0`, `CRYPTO_SLIPPAGE_BPS=0.5`
- `ALPACA_KEY_ID`, `ALPACA_SECRET_KEY`, `ALPACA_BASE_URL`, `ALPACA_DATA_WS_URL`, `ALPACA_OPTIONS_WS_URL`, `ALPACA_OPTIONS_FEED`
- `OPTION_FEE_PER_CONTRACT=0.65`, `OPTION_SLIPPAGE_PER_CONTRACT=0.01`, `OPTION_TARGET_DTE=0` (strict same-day 0DTE; entries pause 15 min before close and open positions are forced flat 10 min before close), `OPTION_CHAIN_REFRESH_SEC=90`
- `LLM_MODEL=opencode/deepseek-v4.1-flash-free`, `LLM_CLI`, `AI_ENABLED=1`, `AI_REFLECT_INTERVAL_SEC`, `AI_RISK_INTERVAL_SEC`
- Risk caps: `RISK_CRYPTO_MAX_EXPOSURE`, `RISK_OPTIONS_MAX_PREMIUM`, `RISK_DAILY_LOSS_LIMIT`, `RISK_MAX_DRAWDOWN`, `RISK_MAX_CONTRACTS_PER_POS`

---

## Verification

- `./build/kestrel --selftest` — JSON & MessagePack round-trips, all five indicator/policy engines (long/short triggers, cost-gate enforcement, option edge/theta gate), policy learning/guardrail bounds, and net-of-cost math.
- Live smoke checks: `curl -s http://127.0.0.1:8787/api/health`, `curl -s http://127.0.0.1:8787/api/state | python3 -m json.tool | head`.
- Manual AI: `curl -s -X POST http://127.0.0.1:8787/api/ai/reflect -H 'Content-Type: application/json' -d '{}'`.

### Known limitations

- Options trading is valid only while the US market is open; outside hours the engine pre-loads chains, keeps streams connected, and shows why entries are blocked.
- The indicative options feed is not NBBO/OPRA; paper fills may differ materially from live fills.
- Crypto fills are simulated in memory at a modeled 5 bps fee + 0.5 bps slippage per side against live top-of-book, not real Kraken order fills.
- `risk_multiplier` is in-memory and resets to 1.00 on restart; learned policies persist.
- No strategy can guarantee profit; fees, spreads, adverse selection and model error can produce losses.
