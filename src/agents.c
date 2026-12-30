#include "agents.h"
#include "db.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

static const char *asset_keys[ASSET_COUNT] = {"BTC", "ETH", "SOL", "SPY", "QQQ"};
static const char *asset_names[ASSET_COUNT] = {"Bitcoin", "Ethereum", "Solana", "S&P 500 ETF", "Nasdaq 100 ETF"};
static const char *strategy_agents[ASSET_COUNT] = {
    "det-BTC-PCM", "det-ETH-FCO", "det-SOL-VSL", "det-SPY-GPD", "det-QQQ-NTC"
};

const char *asset_key_name(int asset) {
    return (asset >= 0 && asset < ASSET_COUNT) ? asset_keys[asset] : "UNK";
}
const char *asset_display_name(int asset) {
    return (asset >= 0 && asset < ASSET_COUNT) ? asset_names[asset] : "Unknown";
}

static void add_agent(Engine *G, const char *name, const char *role, AgentKind kind,
                      const char *model, const char *skills, const char *tools,
                      const char *knowledge_ref) {
    if (G->n_agents >= AGENT_COUNT_MAX) return;
    Agent *a = &G->agents[G->n_agents];
    memset(a, 0, sizeof(*a));
    a->id = G->n_agents;
    snprintf(a->name, sizeof(a->name), "%s", name);
    snprintf(a->role, sizeof(a->role), "%s", role);
    a->kind = kind;
    snprintf(a->model, sizeof(a->model), "%s", model ? model : "deterministic-rules");
    snprintf(a->skills, sizeof(a->skills), "%s", skills);
    snprintf(a->tools, sizeof(a->tools), "%s", tools);
    snprintf(a->knowledge_ref, sizeof(a->knowledge_ref), "%s", knowledge_ref);
    snprintf(a->status, sizeof(a->status), "READY");
    G->n_agents++;
}

void agents_init(Engine *G) {
    G->n_agents = 0;
    add_agent(G, "det-BTC-PCM", "BTC Pulse Cascade Momentum strategy agent",
              AGENT_DET, "deterministic C indicator/policy",
              "microprice cascade; 3-horizon momentum; order-flow confirmation; breakout; funding carry; exhaustion guard; cost-aware sizing",
              "kraken_ticker; memory_ring; internal_perp_broker; policy_store; db_events",
              "BTC PCM");
    add_agent(G, "det-ETH-FCO", "ETH Flow Compression Oscillator strategy agent",
              AGENT_DET, "deterministic C indicator/policy",
              "volatility compression; flow-pressure expansion; range oscillator; carry; mean reversion blend",
              "kraken_ticker; memory_ring; internal_perp_broker; policy_store; db_events",
              "ETH FCO");
    add_agent(G, "det-SOL-VSL", "SOL Velocity Shock Ladder strategy agent",
              AGENT_DET, "deterministic C indicator/policy",
              "velocity shock ladder; trade-intensity burst; flow confirmation; acceleration; exhaustion dampener",
              "kraken_ticker; memory_ring; internal_perp_broker; policy_store; db_events",
              "SOL VSL");
    add_agent(G, "det-SPY-GPD", "SPY options Gamma Pin Drift strategy agent",
              AGENT_DET, "deterministic C indicator/policy",
              "slow drift; VWAP pin; microprice flow; acceleration; option delta/premium cost gate; contract selector",
              "alpaca_iex_ws; alpaca_options_ws; option_chain; alpaca_paper_orders; memory_ring; policy_store",
              "SPY GPD");
    add_agent(G, "det-QQQ-NTC", "QQQ options Nasdaq Thrust Convexity strategy agent",
              AGENT_DET, "deterministic C indicator/policy",
              "thrust; breakout convexity; flow; acceleration; option premium/theta cost gate; contract selector",
              "alpaca_iex_ws; alpaca_options_ws; option_chain; alpaca_paper_orders; memory_ring; policy_store",
              "QQQ NTC");
    add_agent(G, "det-RISK", "Deterministic pre-trade and portfolio risk agent",
              AGENT_DET, "deterministic C rules",
              "exposure caps; daily loss guard; drawdown circuit breaker; spread sanity; market-hours gate; cost floor; probe gate",
              "portfolio_view; market_state; policy_view; alert_sink; db_events",
              "Risk Budget and Circuit Breakers");
    add_agent(G, "det-EXEC", "Execution and order management agent",
              AGENT_DET, "deterministic C execution engine",
              "in-memory perp fills; marketable limit option orders; cancel/replace; fill reconciliation; latency accounting",
              "internal_perp_ledger; alpaca_orders_rest; order_poll; db_events",
              "Latency and Execution Discipline");
    add_agent(G, "det-META", "Self-improvement and portfolio meta agent",
              AGENT_DET, "deterministic online learner (gradient + UCB + regime memory)",
              "expectancy tracking; bounded weight updates; UCB risk posture; regime threshold adaptation; policy persistence",
              "trade_ledger; policy_store; db_events; performance_metrics",
              "Closed-Loop Recursive Learning");
    add_agent(G, "ai-DEEPSEEK-STRATEGIST", "AI Strategist reviewing performance and proposing bounded policy changes",
              AGENT_AI, "opencode/deepseek-v4.1-flash-free",
              "performance review; hypothesis generation; bounded parameter proposal; knowledge synthesis; memory writing",
              "DeepSeek V4.1 Flash (free); knowledge_base; agent_memory; policy_sandbox; trade_ledger; db_events",
              "Closed-Loop Recursive Learning");
    add_agent(G, "ai-DEEPSEEK-RISK", "AI Risk Critic reviewing drawdown, exposure and volatility regime",
              AGENT_AI, "opencode/deepseek-v4.1-flash-free",
              "risk critique; drawdown review; exposure calibration; alert generation; bounded risk posture",
              "DeepSeek V4.1 Flash (free); portfolio_view; knowledge_base; agent_memory; alert_sink; db_events",
              "Risk Budget and Circuit Breakers");

    Agent *ai1 = agent_ai_strategist(G);
    Agent *ai2 = agent_ai_risk(G);
    if (ai1) snprintf(ai1->status, sizeof(ai1->status), "IDLE");
    if (ai2) snprintf(ai2->status, sizeof(ai2->status), "IDLE");
}

static void add_knowledge(Engine *G, int id, const char *topic, const char *asset,
                          const char *title, const char *content, const char *tags, double imp) {
    if (G->n_knowledge >= KNOWLEDGE_MAX) return;
    KnowledgeItem *k = &G->knowledge[G->n_knowledge++];
    memset(k, 0, sizeof(*k));
    k->id = id;
    snprintf(k->topic, sizeof(k->topic), "%s", topic);
    snprintf(k->asset, sizeof(k->asset), "%s", asset);
    snprintf(k->title, sizeof(k->title), "%s", title);
    snprintf(k->content, sizeof(k->content), "%s", content);
    snprintf(k->tags, sizeof(k->tags), "%s", tags);
    k->importance = imp;
}

void agents_seed_knowledge(Engine *G) {
    G->n_knowledge = 0;
    add_knowledge(G, 1, "strategy", "BTC", "BTC Pulse Cascade Momentum (PCM)",
        "PCM fuses a three-horizon microprice cascade (2s/8s/30s EWMAs) with order-flow imbalance, range breakout, funding carry and an exhaustion guard. The score is tanh-compressed and must clear an adaptive, cost-aware threshold. It is designed to ride bursts while refusing entries whose expected move does not cover round-trip taker fees plus spread.",
        "strategy,momentum,microstructure,BTC", 0.95);
    add_knowledge(G, 2, "strategy", "ETH", "ETH Flow Compression Oscillator (FCO)",
        "FCO measures the ratio of short-horizon to long-horizon realized volatility. When flow pressure builds inside a compressed range, the oscillator pays for expansion; when no compression exists, mean-reversion and carry dominate. This gives ETH a different decision policy from BTC.",
        "strategy,compression,orderflow,ETH", 0.95);
    add_knowledge(G, 3, "strategy", "SOL", "SOL Velocity Shock Ladder (VSL)",
        "VSL tracks a shock ladder across 2s, 8s and 30s windows, normalised by per-second volatility, and couples it with trade-intensity bursts and flow. An exhaustion component dampens parabolic spikes. SOL uses faster decay and a wider expected-move budget than BTC/ETH.",
        "strategy,shock,volatility,SOL", 0.95);
    add_knowledge(G, 4, "strategy", "SPY", "SPY Gamma Pin Drift (GPD)",
        "GPD extracts slow drift and VWAP pinning from SPY's real-time underlying stream. Entries buy the shorter-dated near-ATM call for positive drift or put for negative drift. The option contract is chosen for liquidity and delta, and expected option dollars must exceed round-trip spread, fees and estimated theta.",
        "strategy,options,delta,SPY", 0.95);
    add_knowledge(G, 5, "strategy", "QQQ", "QQQ Nasdaq Thrust Convexity (NTC)",
        "NTC is a faster thrust/acceleration model for QQQ: medium-horizon thrust, breakout location, flow and acceleration drive direction; convexity is expressed through near-ATM calls or puts. It has a lower threshold and higher expected-move budget than SPY.",
        "strategy,options,convexity,QQQ", 0.95);
    add_knowledge(G, 6, "risk", "ALL", "Cost-Aware Edge Gate",
        "Every entry must clear an expected-edge gate: score * expected_move_bps >= round_trip_cost_bps * cost_multiplier, with crypto paying 5 bps taker fee per side and options paying bid/ask spread plus per-contract fees. If the gate cannot be met, the system waits rather than churning.",
        "risk,cost,execution", 0.9);
    add_knowledge(G, 7, "risk", "ALL", "Anti-Zero-Trade Probe Policy",
        "A strategy that never trades cannot learn. Inactivity decays the entry threshold toward a probe floor, but never below the cost-aware edge gate. Minimum-size probe trades collect evidence during ambiguous regimes without violating the cost floor.",
        "risk,learning,probe", 0.9);
    add_knowledge(G, 8, "risk", "ALL", "Risk Budget and Circuit Breakers",
        "Sleeves are isolated: crypto paper ledger and Alpaca paper options. Exposure caps, per-trade stops/trailing stops, daily loss limits and drawdown circuit breakers protect capital. Exits and risk reduction are never blocked by the profit gate.",
        "risk,drawdown,circuitbreaker", 0.95);
    add_knowledge(G, 9, "self-improvement", "ALL", "Closed-Loop Recursive Learning",
        "Closed trades update policy weights by bounded gradient steps, choose a risk posture through UCB bandit feedback, and adapt per-regime thresholds. The DeepSeek V4.1 Flash AI Strategist periodically reviews performance, knowledge and memory, then proposes bounded parameter changes that deterministic guardrails clamp and apply.",
        "ai,learning,bandit,reflection", 0.95);
    add_knowledge(G, 10, "execution", "ALL", "Latency and Execution Discipline",
        "Market data is parsed and evaluated in-memory in C. Feed threads run the hot path under a single fast state lock with no blocking I/O. Order submission, Postgres persistence and AI calls are asynchronous. Options orders are marketable limit orders with cancel/replace after a short timeout.",
        "execution,latency,C", 0.85);
    add_knowledge(G, 11, "microstructure", "ALL", "Kraken Derivatives Stream Mapping",
        "The unified public endpoint wss://uws.kraken.com/v2/public requires asset_class=derivatives and channels such as ticker. PF_XBTUSD, PF_ETHUSD and PF_SOLUSD provide bid, ask, last, mark, sizes, volume and funding. Ticker snapshots seed state and updates drive decisions.",
        "kraken,websocket,microstructure", 0.85);
    add_knowledge(G, 12, "microstructure", "ALL", "Alpaca Options Data Reality",
        "The supplied Alpaca paper key is approved for options level 3 but lacks OPRA data entitlement. The system therefore uses the real-time IEX stock websocket for SPY/QQQ and the MessagePack options websocket on the indicative feed for contract quotes, with REST snapshots as a fallback. Upgrade to OPRA by setting ALPACA_OPTIONS_WS_URL to .../v1beta1/opra.",
        "alpaca,websocket,options,msgpack", 0.85);
}

Agent *agent_find(Engine *G, const char *name) {
    for (int i = 0; i < G->n_agents; i++) {
        if (strcmp(G->agents[i].name, name) == 0) return &G->agents[i];
    }
    return NULL;
}

Agent *agent_for_asset(Engine *G, int asset) {
    if (asset < 0 || asset >= ASSET_COUNT) return NULL;
    return agent_find(G, strategy_agents[asset]);
}

Agent *agent_ai_strategist(Engine *G) { return agent_find(G, "ai-DEEPSEEK-STRATEGIST"); }
Agent *agent_ai_risk(Engine *G) { return agent_find(G, "ai-DEEPSEEK-RISK"); }

void agent_memory_push(Engine *G, Agent *a, const char *kind, const char *content, double importance) {
    (void)G;
    if (!a) return;
    MemEntry *m = &a->mem[a->mem_head];
    memset(m, 0, sizeof(*m));
    m->ts_ns = now_ns();
    snprintf(m->kind, sizeof(m->kind), "%s", kind ? kind : "note");
    snprintf(m->content, sizeof(m->content), "%s", content ? content : "");
    m->importance = importance;
    a->mem_head = (a->mem_head + 1) % AGENT_MEM_MAX;
    if (a->mem_count < AGENT_MEM_MAX) a->mem_count++;
    db_save_memory(a->name, m->kind, m->content, importance, a->name, "{}");
}

void agent_record_latency(Agent *a, double us) {
    if (!a) return;
    a->last_latency_us = us;
    a->avg_latency_us = a->avg_latency_us <= 0.0 ? us : (0.90 * a->avg_latency_us + 0.10 * us);
}

void agent_log_run(Engine *G, Agent *a, const char *kind, const char *status,
                   uint64_t latency_us, const char *summary) {
    (void)G;
    if (!a) return;
    a->runs++;
    a->last_run_ns = now_ns();
    snprintf(a->status, sizeof(a->status), "%s", status ? status : "READY");
    if (summary) snprintf(a->last_summary, sizeof(a->last_summary), "%s", summary);
    db_save_agent_run(a->name, kind, status, latency_us, summary, "{}");
}

void agents_attribute_trade(Engine *G, int asset, const TradeRecord *t) {
    Agent *a = agent_for_asset(G, asset);
    if (a) {
        a->trades++;
        if (t->pnl_net > 0) a->wins++; else a->losses++;
        a->gross_pnl += t->pnl_gross;
        a->net_pnl += t->pnl_net;
        a->fees += t->fees;
        char note[256];
        snprintf(note, sizeof(note), "%s %s %s qty=%.4f net=$%.2f (%.2f%%) exit=%s",
                 t->asset_name, t->side > 0 ? "LONG" : "SHORT", asset_keys[asset],
                 t->qty, t->pnl_net, t->return_pct, t->exit_reason);
        agent_memory_push(G, a, "trade", note, t->pnl_net > 0 ? 0.8 : 0.6);
        db_save_agent_perf(a);
    }
    Policy *p = &G->policies[asset];
    Agent *ai = agent_ai_strategist(G);
    if (ai && p->ai_influenced) {
        ai->attributed_trades++;
        ai->attributed_pnl += t->pnl_net;
        ai->trades++;
        if (t->pnl_net > 0) ai->wins++; else ai->losses++;
        ai->gross_pnl += t->pnl_gross;
        ai->net_pnl += t->pnl_net;
        ai->fees += t->fees;
        db_save_agent_perf(ai);
    }
    Agent *meta = agent_find(G, "det-META");
    if (meta) {
        meta->decisions++;
        meta->last_run_ns = now_ns();
    }
    Agent *risk = agent_find(G, "det-RISK");
    if (risk) {
        risk->decisions++;
        risk->last_run_ns = now_ns();
        agent_record_latency(risk, 2.0);
    }
    Agent *exec = agent_find(G, "det-EXEC");
    if (exec) {
        exec->decisions++;
        exec->last_run_ns = now_ns();
    }
}

static int token_match(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    return strcasestr(hay, needle) != NULL;
}

int agents_knowledge_context(Engine *G, int asset, const char *query, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    typedef struct { int idx; double score; } KScore;
    KScore scores[KNOWLEDGE_MAX];
    int n = 0;
    char qcopy[256];
    snprintf(qcopy, sizeof(qcopy), "%s", query ? query : "");
    char *tokens[16]; int nt = 0;
    for (char *p = strtok(qcopy, " ,;:_-"); p && nt < 16; p = strtok(NULL, " ,;:_-")) {
        if (strlen(p) >= 3) tokens[nt++] = p;
    }
    const char *ak = asset_key_name(asset);
    for (int i = 0; i < G->n_knowledge; i++) {
        KnowledgeItem *k = &G->knowledge[i];
        double s = k->importance * 0.2;
        if (strcasecmp(k->asset, ak) == 0) s += 0.5;
        else if (strcasecmp(k->asset, "ALL") == 0) s += 0.15;
        for (int j = 0; j < nt; j++) {
            if (token_match(k->title, tokens[j])) s += 0.35;
            if (token_match(k->content, tokens[j])) s += 0.12;
            if (token_match(k->tags, tokens[j])) s += 0.2;
        }
        scores[n].idx = i; scores[n].score = s; n++;
    }
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (scores[j].score > scores[i].score) { KScore t = scores[i]; scores[i] = scores[j]; scores[j] = t; }
        }
    }
    size_t used = 0;
    int added = 0;
    for (int i = 0; i < n && added < 4; i++) {
        if (scores[i].score < 0.25) break;
        KnowledgeItem *k = &G->knowledge[scores[i].idx];
        int written = snprintf(out + used, cap - used, "[%s/%s] %s: %.420s\n", k->topic, k->asset, k->title, k->content);
        if (written < 0 || (size_t)written >= cap - used) break;
        used += (size_t)written;
        added++;
    }
    return added;
}
