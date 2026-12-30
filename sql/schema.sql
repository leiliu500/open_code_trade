-- KESTREL trading system schema (PostgreSQL 14+)

CREATE TABLE IF NOT EXISTS system_state (
    key text PRIMARY KEY,
    value jsonb NOT NULL DEFAULT '{}'::jsonb,
    updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS policies (
    asset text PRIMARY KEY,
    params jsonb NOT NULL,
    version integer NOT NULL DEFAULT 1,
    updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS trades (
    id bigserial PRIMARY KEY,
    trade_uid text UNIQUE NOT NULL,
    asset text NOT NULL,
    venue text NOT NULL,
    strategy text NOT NULL,
    agent text NOT NULL,
    side text NOT NULL,
    qty double precision NOT NULL,
    entry_price double precision NOT NULL,
    exit_price double precision NOT NULL,
    entry_ts timestamptz NOT NULL,
    exit_ts timestamptz NOT NULL,
    hold_ms bigint NOT NULL,
    pnl_gross double precision NOT NULL,
    fees double precision NOT NULL,
    pnl_net double precision NOT NULL,
    return_pct double precision NOT NULL,
    entry_score double precision NOT NULL,
    exit_score double precision NOT NULL,
    exit_reason text NOT NULL,
    probe boolean NOT NULL DEFAULT false,
    option_symbol text,
    meta jsonb NOT NULL DEFAULT '{}'::jsonb,
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS trades_asset_idx ON trades(asset, exit_ts DESC);
CREATE INDEX IF NOT EXISTS trades_exit_ts_idx ON trades(exit_ts DESC);

CREATE TABLE IF NOT EXISTS orders (
    id bigserial PRIMARY KEY,
    order_uid text UNIQUE NOT NULL,
    trade_uid text,
    asset text NOT NULL,
    venue text NOT NULL,
    symbol text NOT NULL,
    side text NOT NULL,
    qty double precision NOT NULL,
    order_type text NOT NULL,
    limit_price double precision,
    status text NOT NULL,
    filled_qty double precision DEFAULT 0,
    avg_fill_price double precision,
    broker_id text,
    ts timestamptz NOT NULL DEFAULT now(),
    raw jsonb NOT NULL DEFAULT '{}'::jsonb
);
CREATE INDEX IF NOT EXISTS orders_ts_idx ON orders(ts DESC);

CREATE TABLE IF NOT EXISTS signals (
    id bigserial PRIMARY KEY,
    ts timestamptz NOT NULL DEFAULT now(),
    asset text NOT NULL,
    agent text NOT NULL,
    indicator text NOT NULL,
    score double precision NOT NULL,
    threshold double precision NOT NULL,
    edge_bps double precision NOT NULL,
    cost_bps double precision NOT NULL,
    action text NOT NULL,
    regime text NOT NULL,
    features jsonb NOT NULL DEFAULT '{}'::jsonb
);
CREATE INDEX IF NOT EXISTS signals_ts_idx ON signals(ts DESC);
CREATE INDEX IF NOT EXISTS signals_asset_idx ON signals(asset, ts DESC);

CREATE TABLE IF NOT EXISTS agent_runs (
    id bigserial PRIMARY KEY,
    ts timestamptz NOT NULL DEFAULT now(),
    agent text NOT NULL,
    kind text NOT NULL,
    status text NOT NULL,
    latency_us bigint NOT NULL DEFAULT 0,
    summary text,
    metrics jsonb NOT NULL DEFAULT '{}'::jsonb
);

CREATE TABLE IF NOT EXISTS agent_memory (
    id bigserial PRIMARY KEY,
    ts timestamptz NOT NULL DEFAULT now(),
    agent text NOT NULL,
    memory_type text NOT NULL,
    content text NOT NULL,
    importance double precision NOT NULL DEFAULT 0.5,
    tags text[] NOT NULL DEFAULT '{}',
    meta jsonb NOT NULL DEFAULT '{}'::jsonb
);
CREATE INDEX IF NOT EXISTS agent_memory_agent_idx ON agent_memory(agent, ts DESC);

CREATE TABLE IF NOT EXISTS knowledge (
    id serial PRIMARY KEY,
    topic text NOT NULL,
    asset text NOT NULL DEFAULT 'ALL',
    title text NOT NULL,
    content text NOT NULL,
    tags text[] NOT NULL DEFAULT '{}',
    importance double precision NOT NULL DEFAULT 0.7,
    updated_at timestamptz NOT NULL DEFAULT now(),
    UNIQUE (topic, asset, title)
);

CREATE TABLE IF NOT EXISTS ai_reflections (
    id bigserial PRIMARY KEY,
    ts timestamptz NOT NULL DEFAULT now(),
    model text NOT NULL,
    agent text NOT NULL,
    trigger text NOT NULL,
    prompt_summary text,
    response jsonb,
    applied boolean NOT NULL DEFAULT false,
    error text
);
CREATE INDEX IF NOT EXISTS ai_reflections_ts_idx ON ai_reflections(ts DESC);

CREATE TABLE IF NOT EXISTS alerts (
    id bigserial PRIMARY KEY,
    ts timestamptz NOT NULL DEFAULT now(),
    severity text NOT NULL,
    source text NOT NULL,
    title text NOT NULL,
    message text NOT NULL,
    acknowledged boolean NOT NULL DEFAULT false
);
CREATE INDEX IF NOT EXISTS alerts_ts_idx ON alerts(ts DESC);

CREATE TABLE IF NOT EXISTS equity_snapshots (
    ts timestamptz NOT NULL DEFAULT now(),
    crypto_equity double precision NOT NULL,
    options_equity double precision NOT NULL,
    total_equity double precision NOT NULL,
    crypto_realized double precision NOT NULL,
    options_realized double precision NOT NULL,
    crypto_unrealized double precision NOT NULL,
    options_unrealized double precision NOT NULL,
    fees double precision NOT NULL,
    exposure double precision NOT NULL,
    meta jsonb NOT NULL DEFAULT '{}'::jsonb
);
CREATE INDEX IF NOT EXISTS equity_ts_idx ON equity_snapshots(ts DESC);

CREATE TABLE IF NOT EXISTS market_samples (
    ts timestamptz NOT NULL DEFAULT now(),
    asset text NOT NULL,
    price double precision NOT NULL,
    bid double precision,
    ask double precision,
    score double precision,
    regime text,
    extra jsonb NOT NULL DEFAULT '{}'::jsonb
);
CREATE INDEX IF NOT EXISTS market_samples_asset_ts_idx ON market_samples(asset, ts DESC);

CREATE TABLE IF NOT EXISTS agent_performance (
    agent text PRIMARY KEY,
    kind text NOT NULL,
    runs bigint NOT NULL DEFAULT 0,
    trades integer NOT NULL DEFAULT 0,
    wins integer NOT NULL DEFAULT 0,
    losses integer NOT NULL DEFAULT 0,
    gross_pnl double precision NOT NULL DEFAULT 0,
    net_pnl double precision NOT NULL DEFAULT 0,
    fees double precision NOT NULL DEFAULT 0,
    avg_latency_us double precision NOT NULL DEFAULT 0,
    max_drawdown double precision NOT NULL DEFAULT 0,
    last_summary text,
    updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS option_contracts (
    symbol text PRIMARY KEY,
    underlying text NOT NULL,
    option_type text NOT NULL,
    strike double precision NOT NULL,
    expiration date NOT NULL,
    bid double precision,
    ask double precision,
    last double precision,
    delta double precision,
    iv double precision,
    theta double precision,
    quote_ts timestamptz,
    active boolean NOT NULL DEFAULT true,
    updated_at timestamptz NOT NULL DEFAULT now()
);

-- Seed knowledge base (idempotent)
INSERT INTO knowledge (topic, asset, title, content, tags, importance) VALUES
('strategy','BTC','BTC Pulse Cascade Momentum (PCM)','PCM fuses a three-horizon microprice cascade (2s/8s/30s EWMAs) with order-flow imbalance, range breakout, funding carry and an exhaustion guard. The score is tanh-compressed and must clear an adaptive, cost-aware threshold. It is designed to ride bursts while refusing entries whose expected move does not cover round-trip taker fees plus spread.','{strategy,momentum,microstructure,BTC}',0.95),
('strategy','ETH','ETH Flow Compression Oscillator (FCO)','FCO measures the ratio of short-horizon to long-horizon realized volatility. When flow pressure builds inside a compressed range, the oscillator pays for expansion; when no compression exists, mean-reversion and carry dominate. This gives ETH a different decision policy from BTC.','{strategy,compression,orderflow,ETH}',0.95),
('strategy','SOL','SOL Velocity Shock Ladder (VSL)','VSL tracks a shock ladder across 2s, 8s and 30s windows, normalised by per-second volatility, and couples it with trade-intensity bursts and flow. An exhaustion component dampens parabolic spikes. SOL uses faster decay and a wider expected-move budget than BTC/ETH.','{strategy,shock,volatility,SOL}',0.95),
('strategy','SPY','SPY Gamma Pin Drift (GPD)','GPD extracts slow drift and VWAP pinning from the SPY real-time underlying stream. Entries buy the shorter-dated near-ATM call for positive drift or put for negative drift. The option contract is chosen for liquidity and delta, and expected option dollars must exceed round-trip spread, fees and estimated theta.','{strategy,options,delta,SPY}',0.95),
('strategy','QQQ','QQQ Nasdaq Thrust Convexity (NTC)','NTC is a faster thrust/acceleration model for QQQ: medium-horizon thrust, breakout location, flow and acceleration drive direction; convexity is expressed through near-ATM calls or puts. It has a lower threshold and higher expected-move budget than SPY.','{strategy,options,convexity,QQQ}',0.95),
('risk','ALL','Cost-Aware Edge Gate','Every entry must clear an expected-edge gate: score * expected_move_bps >= round_trip_cost_bps * cost_multiplier, with crypto paying 5 bps taker fee per side and options paying bid/ask spread plus per-contract fees. If the gate cannot be met, the system waits rather than churning.','{risk,cost,execution}',0.9),
('risk','ALL','Anti-Zero-Trade Probe Policy','A strategy that never trades cannot learn. Inactivity decays the entry threshold toward a probe floor, but never below the cost-aware edge gate. Minimum-size probe trades collect evidence during ambiguous regimes without violating the cost floor.','{risk,learning,probe}',0.9),
('risk','ALL','Risk Budget and Circuit Breakers','Sleeves are isolated: crypto paper ledger and Alpaca paper options. Exposure caps, per-trade stops/trailing stops, daily loss limits and drawdown circuit breakers protect capital. Exits and risk reduction are never blocked by the profit gate.','{risk,drawdown,circuitbreaker}',0.95),
('self-improvement','ALL','Closed-Loop Recursive Learning','Closed trades update policy weights by bounded gradient steps, choose a risk posture through UCB bandit feedback, and adapt per-regime thresholds. The DeepSeek V4.1 Flash AI Strategist periodically reviews performance, knowledge and memory, then proposes bounded parameter changes that deterministic guardrails clamp and apply.','{ai,learning,bandit,reflection}',0.95),
('execution','ALL','Latency and Execution Discipline','Market data is parsed and evaluated in-memory in C. Feed threads run the hot path under a single fast state lock with no blocking I/O. Order submission, Postgres persistence and AI calls are asynchronous. Options orders are marketable limit orders with cancel/replace after a short timeout.','{execution,latency,C}',0.85),
('microstructure','ALL','Kraken Derivatives Stream Mapping','The unified public endpoint wss://uws.kraken.com/v2/public requires asset_class=derivatives and channels such as ticker. PF_XBTUSD, PF_ETHUSD and PF_SOLUSD provide bid, ask, last, mark, sizes, volume and funding. Ticker snapshots seed state and updates drive decisions.','{kraken,websocket,microstructure}',0.85),
('microstructure','ALL','Alpaca Options Data Reality','The supplied Alpaca paper key is approved for options level 3 but lacks OPRA data entitlement. The system therefore uses the real-time IEX stock websocket for SPY/QQQ and the MessagePack options websocket on the indicative feed for contract quotes, with REST snapshots as a fallback. Upgrade to OPRA by setting ALPACA_OPTIONS_WS_URL to .../v1beta1/opra.','{alpaca,websocket,options,msgpack}',0.85)
ON CONFLICT (topic, asset, title) DO UPDATE SET content = EXCLUDED.content, tags = EXCLUDED.tags, importance = EXCLUDED.importance, updated_at = now();
