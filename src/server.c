#include "server.h"
#include "engine.h"
#include "ai.h"
#include "strategy.h"
#include "util.h"
#include "agents.h"
#include "db.h"
#include "json.h"
#include "lottery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

static Engine *g_srv_engine = NULL;
static int g_srv_stop = 0;
static int g_srv_fd = -1;
static pthread_t g_srv_thread;

static const char *g_assets[ASSET_COUNT] = {"BTC", "ETH", "SOL", "SPY", "QQQ"};
static const char *g_comp_labels[ASSET_COUNT][COMP_COUNT] = {
    {"Cascade Momentum", "Micro-Flow", "Breakout Position", "Funding Carry", "Accel / Shock", "Exhaustion Guard"},
    {"Compression Drift", "Flow Expansion", "Range Bias", "Funding Carry", "Accel / Shock", "Exhaustion Guard"},
    {"Shock Ladder", "Flow + Microprice", "Range Burst", "Trade Intensity", "Accel / Shock", "Exhaustion Guard"},
    {"Slow Drift", "Flow + Microprice", "VWAP Pin", "Carry (n/a)", "Accel / Shock", "Exhaustion Guard"},
    {"Thrust", "Breakout Location", "Flow + Microprice", "Acceleration", "Carry (n/a)", "Exhaustion Guard"}
};

/* ------------------------------------------------------------------ */
/* JSON helpers                                                        */
/* ------------------------------------------------------------------ */

static double jnum_safe(double v) { return isfinite(v) ? v : 0.0; }

static void ja_num(StrBuf *sb, double v) { sb_printf(sb, "%.10g", jnum_safe(v)); }
static void ja_str(StrBuf *sb, const char *s) { sb_append_json_str(sb, s ? s : ""); }
static void ja_bool(StrBuf *sb, int v) { sb_append(sb, v ? "true" : "false"); }
static void ja_key_str(StrBuf *sb, const char *k, const char *v) { sb_printf(sb, "\"%s\":", k); ja_str(sb, v); }
static void ja_key_num(StrBuf *sb, const char *k, double v) { sb_printf(sb, "\"%s\":", k); ja_num(sb, v); }
static void ja_key_int(StrBuf *sb, const char *k, long long v) { sb_printf(sb, "\"%s\":%lld", k, v); }
static void ja_key_bool(StrBuf *sb, const char *k, int v) { sb_printf(sb, "\"%s\":", k); ja_bool(sb, v); }

static void ja_iso(StrBuf *sb, const char *k, uint64_t ns) {
    char buf[48] = "";
    if (ns) format_ts_iso(ns, buf, sizeof(buf));
    sb_printf(sb, "\"%s\":", k);
    ja_str(sb, buf);
}

static const char *action_str(int a) {
    return a == ACT_LONG ? "LONG" : (a == ACT_SHORT ? "SHORT" : "HOLD");
}

static const char *pos_status_str(int s) {
    switch (s) {
        case POS_PENDING_ENTRY: return "PENDING_ENTRY";
        case POS_OPEN: return "OPEN";
        case POS_PENDING_EXIT: return "PENDING_EXIT";
        default: return "FLAT";
    }
}

static const char *feed_name(int idx) {
    switch (idx) {
        case 0: return "kraken";
        case 1: return "stocks";
        case 2: return "options";
        case 3: return "rest";
        default: return "feed";
    }
}

static double asset_mid(const AssetInfo *ai) {
    double bid = ai->bid, ask = ai->ask, mid = 0;
    if (bid > 0 && ask > 0 && ask >= bid) mid = (bid + ask) * 0.5;
    else if (ai->last > 0) mid = ai->last;
    else if (ai->mark > 0) mid = ai->mark;
    return mid;
}

static void emit_position(StrBuf *sb, Engine *G, int asset, uint64_t now) {
    Position *p = &G->positions[asset];
    if (p->status == POS_FLAT) { sb_append(sb, "null"); return; }
    double mark, unreal;
    if (asset < 3) {
        AssetInfo *ai = &G->assets[asset];
        mark = asset_mid(ai);
        if (mark <= 0) mark = p->entry_price;
        unreal = engine_crypto_position_unrealized_locked(G, asset);
    } else {
        mark = p->mark_price > 0 ? p->mark_price : p->entry_price;
        unreal = (mark - p->entry_price) * 100.0 * p->qty * (p->side >= 0 ? 1.0 : -1.0) - 2.0 * p->fees_entry;
    }
    double notional = asset < 3 ? mark * p->qty : mark * 100.0 * p->qty;
    sb_append(sb, "{");
    ja_key_str(sb, "status", pos_status_str(p->status)); sb_append(sb, ",");
    ja_key_str(sb, "side", p->side > 0 ? "LONG" : "SHORT"); sb_append(sb, ",");
    ja_key_int(sb, "side_sign", p->side); sb_append(sb, ",");
    ja_key_num(sb, "qty", p->qty); sb_append(sb, ",");
    ja_key_num(sb, "entry_price", p->entry_price); sb_append(sb, ",");
    ja_key_num(sb, "mark_price", mark); sb_append(sb, ",");
    ja_key_num(sb, "notional", notional); sb_append(sb, ",");
    ja_key_num(sb, "stop_price", p->stop_price); sb_append(sb, ",");
    ja_key_num(sb, "target_price", p->target_price); sb_append(sb, ",");
    ja_key_num(sb, "best_price", p->best_price); sb_append(sb, ",");
    ja_key_num(sb, "trail_price", p->trail_price); sb_append(sb, ",");
    ja_key_num(sb, "fees_entry", p->fees_entry); sb_append(sb, ",");
    ja_key_num(sb, "unrealized", unreal); sb_append(sb, ",");
    ja_key_num(sb, "unrealized_pct", p->entry_price > 0 ? unreal / (p->entry_price * (asset < 3 ? p->qty : 100.0 * p->qty)) * 100.0 : 0.0); sb_append(sb, ",");
    sb_printf(sb, "\"open_ts\":%llu,", (unsigned long long)p->open_ns);
    ja_iso(sb, "open_iso", p->open_ns); sb_append(sb, ",");
    ja_key_int(sb, "hold_s", p->open_ns && now > p->open_ns ? (long long)((now - p->open_ns) / 1000000000ULL) : 0); sb_append(sb, ",");
    ja_key_num(sb, "entry_score", p->entry_score); sb_append(sb, ",");
    ja_key_num(sb, "entry_edge_bps", p->entry_edge_bps); sb_append(sb, ",");
    ja_key_num(sb, "entry_cost_bps", p->entry_cost_bps); sb_append(sb, ",");
    ja_key_num(sb, "entry_threshold", p->entry_threshold); sb_append(sb, ",");
    ja_key_bool(sb, "probe", p->probe); sb_append(sb, ",");
    ja_key_int(sb, "arm", p->arm); sb_append(sb, ",");
    ja_key_int(sb, "regime", p->regime); sb_append(sb, ",");
    ja_key_str(sb, "strategy", p->strategy); sb_append(sb, ",");
    ja_key_str(sb, "agent", p->agent); sb_append(sb, ",");
    ja_key_str(sb, "trade_uid", p->trade_uid); sb_append(sb, ",");
    ja_key_str(sb, "exit_reason", p->exit_reason); sb_append(sb, ",");
    ja_key_str(sb, "option_symbol", p->option_symbol); sb_append(sb, ",");
    ja_key_num(sb, "strike", p->strike); sb_append(sb, ",");
    ja_key_str(sb, "expiry", p->expiry); sb_append(sb, ",");
    ja_key_num(sb, "pending_limit", p->pending_limit); sb_append(sb, ",");
    ja_key_str(sb, "broker_order_id", p->broker_order_id);
    sb_append(sb, "}");
}

static void emit_contract(StrBuf *sb, Engine *G, int asset, int slot, uint64_t now) {
    OptionContract *c = &G->options[asset][slot];
    if (!c->valid) { sb_append(sb, "null"); return; }
    sb_append(sb, "{");
    ja_key_int(sb, "slot", slot); sb_append(sb, ",");
    ja_key_str(sb, "symbol", c->symbol); sb_append(sb, ",");
    char t[2] = { c->type ? c->type : 'C', 0 };
    ja_key_str(sb, "type", t); sb_append(sb, ",");
    ja_key_num(sb, "strike", c->strike); sb_append(sb, ",");
    ja_key_str(sb, "expiry", c->expiry); sb_append(sb, ",");
    ja_key_int(sb, "dte", c->dte); sb_append(sb, ",");
    ja_key_num(sb, "bid", c->bid); sb_append(sb, ",");
    ja_key_num(sb, "ask", c->ask); sb_append(sb, ",");
    ja_key_num(sb, "mid", c->mid); sb_append(sb, ",");
    ja_key_num(sb, "last", c->last); sb_append(sb, ",");
    ja_key_num(sb, "delta", c->delta); sb_append(sb, ",");
    ja_key_num(sb, "gamma", c->gamma); sb_append(sb, ",");
    ja_key_num(sb, "theta", c->theta); sb_append(sb, ",");
    ja_key_num(sb, "vega", c->vega); sb_append(sb, ",");
    ja_key_num(sb, "iv", c->iv); sb_append(sb, ",");
    ja_key_num(sb, "open_interest", c->open_interest); sb_append(sb, ",");
    ja_key_num(sb, "spread_pct", c->spread_pct); sb_append(sb, ",");
    ja_key_str(sb, "quote_source", c->quote_source == 1 ? "stream" : (c->quote_source == 2 ? "REST" : "none")); sb_append(sb, ",");
    ja_key_num(sb, "quote_age_ms", c->quote_ts_ns && now > c->quote_ts_ns ? (double)(now - c->quote_ts_ns) / 1e6 : 0); sb_append(sb, ",");
    ja_key_int(sb, "quote_count", c->quote_count);
    sb_append(sb, "}");
}

static void emit_asset(StrBuf *sb, Engine *G, int asset, uint64_t now) {
    AssetInfo *ai = &G->assets[asset];
    StrategyState *st = &G->states[asset];
    Policy *p = &G->policies[asset];
    sb_append(sb, "{");
    ja_key_int(sb, "id", asset); sb_append(sb, ",");
    ja_key_str(sb, "asset", g_assets[asset]); sb_append(sb, ",");
    ja_key_str(sb, "name", asset_display_name(asset)); sb_append(sb, ",");
    ja_key_str(sb, "venue", ai->venue); sb_append(sb, ",");
    ja_key_str(sb, "stream_symbol", ai->stream_symbol); sb_append(sb, ",");
    ja_key_bool(sb, "is_option", ai->is_option); sb_append(sb, ",");
    ja_key_str(sb, "strategy_name", p->strategy_name); sb_append(sb, ",");
    sb_append(sb, "\"indicator\":{");
    ja_key_str(sb, "name", ai->indicator_name); sb_append(sb, ",");
    ja_key_str(sb, "short", ai->indicator_short); sb_append(sb, ",");
    ja_key_str(sb, "description", ai->indicator_desc);
    sb_append(sb, "},");

    sb_append(sb, "\"market\":{");
    ja_key_num(sb, "bid", ai->bid); sb_append(sb, ",");
    ja_key_num(sb, "ask", ai->ask); sb_append(sb, ",");
    ja_key_num(sb, "last", ai->last); sb_append(sb, ",");
    ja_key_num(sb, "mark", ai->mark); sb_append(sb, ",");
    ja_key_num(sb, "prev_mark", ai->prev_mark); sb_append(sb, ",");
    ja_key_num(sb, "bid_qty", ai->bid_qty); sb_append(sb, ",");
    ja_key_num(sb, "ask_qty", ai->ask_qty); sb_append(sb, ",");
    ja_key_num(sb, "volume", ai->volume); sb_append(sb, ",");
    ja_key_num(sb, "funding", ai->funding); sb_append(sb, ",");
    ja_key_num(sb, "session_high", ai->session_high); sb_append(sb, ",");
    ja_key_num(sb, "session_low", ai->session_low); sb_append(sb, ",");
    ja_key_int(sb, "ticks", (long long)ai->tick_count); sb_append(sb, ",");
    ja_key_int(sb, "updates", (long long)st->updates); sb_append(sb, ",");
    ja_key_bool(sb, "has_market", ai->has_market); sb_append(sb, ",");
    ja_key_num(sb, "tick_age_ms", ai->last_tick_ns && now > ai->last_tick_ns ? (double)(now - ai->last_tick_ns) / 1e6 : 0); sb_append(sb, ",");
    ja_key_num(sb, "latency_ema_us", ai->latency_ema_us); sb_append(sb, ",");
    ja_key_num(sb, "latency_max_us", ai->latency_max_us);
    sb_append(sb, "},");

    double rt_cost = 2.0 * (G->cfg->crypto_fee_bps + G->cfg->crypto_slippage_bps);
    double cost_gate = asset < 3 ? rt_cost * p->cost_mult : st->last_option_cost_bps * p->cost_mult;
    sb_append(sb, "\"strategy\":{");
    ja_key_num(sb, "score", st->last_score); sb_append(sb, ",");
    ja_key_num(sb, "raw_score", st->last_raw); sb_append(sb, ",");
    ja_key_num(sb, "strength", st->strength); sb_append(sb, ",");
    ja_key_num(sb, "threshold", p->threshold); sb_append(sb, ",");
    ja_key_num(sb, "threshold_initial", p->threshold_initial); sb_append(sb, ",");
    ja_key_num(sb, "threshold_min", p->threshold_min); sb_append(sb, ",");
    ja_key_num(sb, "threshold_max", p->threshold_max); sb_append(sb, ",");
    ja_key_num(sb, "probe_floor", p->probe_floor); sb_append(sb, ",");
    ja_key_num(sb, "effective_threshold", st->last_eff_threshold); sb_append(sb, ",");
    ja_key_num(sb, "exit_threshold", p->exit_threshold); sb_append(sb, ",");
    ja_key_num(sb, "edge_bps", st->last_edge_bps); sb_append(sb, ",");
    ja_key_num(sb, "cost_bps", st->last_cost_bps); sb_append(sb, ",");
    ja_key_num(sb, "cost_gate_bps", cost_gate); sb_append(sb, ",");
    ja_key_num(sb, "option_edge_bps", st->last_option_edge_bps); sb_append(sb, ",");
    ja_key_num(sb, "option_cost_bps", st->last_option_cost_bps); sb_append(sb, ",");
    ja_key_num(sb, "spread_bps", st->spread_bps); sb_append(sb, ",");
    ja_key_num(sb, "vol_bps", st->vol_bps); sb_append(sb, ",");
    ja_key_num(sb, "vol_slow_bps", st->vol_slow_bps); sb_append(sb, ",");
    ja_key_num(sb, "compression", st->compression); sb_append(sb, ",");
    ja_key_num(sb, "range_pos", st->range_pos); sb_append(sb, ",");
    ja_key_num(sb, "stop_bps", st->stop_bps); sb_append(sb, ",");
    ja_key_num(sb, "tp_bps", st->tp_bps); sb_append(sb, ",");
    ja_key_str(sb, "regime", st->regime_name); sb_append(sb, ",");
    ja_key_int(sb, "regime_id", st->regime); sb_append(sb, ",");
    ja_key_str(sb, "action", action_str(st->last_action)); sb_append(sb, ",");
    ja_key_str(sb, "block_reason", st->block_reason); sb_append(sb, ",");
    ja_key_bool(sb, "ai_influenced", p->ai_influenced); sb_append(sb, ",");
    ja_key_int(sb, "version", p->version); sb_append(sb, ",");
    ja_key_int(sb, "arm", p->arm); sb_append(sb, ",");
    ja_key_str(sb, "last_ai_note", p->last_ai_note); sb_append(sb, ",");
    ja_key_int(sb, "updates", (long long)st->updates);
    sb_append(sb, "},");

    sb_append(sb, "\"policy\":{");
    ja_key_num(sb, "w0", p->w[0]); sb_append(sb, ",");
    sb_append(sb, "\"weights\":[");
    for (int i = 0; i < COMP_COUNT; i++) sb_printf(sb, "%s%.6g", i ? "," : "", p->w[i]);
    sb_append(sb, "],\"comp_labels\":[");
    for (int i = 0; i < COMP_COUNT; i++) { if (i) sb_append(sb, ","); ja_str(sb, g_comp_labels[asset][i]); }
    sb_append(sb, "],");
    ja_key_num(sb, "expected_move_bps", p->expected_move_bps); sb_append(sb, ",");
    ja_key_num(sb, "cost_mult", p->cost_mult); sb_append(sb, ",");
    ja_key_num(sb, "opt_tp_pct", p->opt_tp_pct); sb_append(sb, ",");
    ja_key_num(sb, "opt_sl_pct", p->opt_sl_pct); sb_append(sb, ",");
    ja_key_num(sb, "opt_trail_pct", p->opt_trail_pct); sb_append(sb, ",");
    ja_key_num(sb, "opt_max_hold_s", p->opt_max_hold_s); sb_append(sb, ",");
    ja_key_num(sb, "max_hold_s", p->max_hold_s); sb_append(sb, ",");
    ja_key_num(sb, "cooldown_s", p->cooldown_s); sb_append(sb, ",");
    ja_key_num(sb, "probe_after_s", p->probe_after_s); sb_append(sb, ",");
    ja_key_num(sb, "min_hold_s", p->min_hold_s); sb_append(sb, ",");
    ja_key_int(sb, "max_contracts", p->max_contracts); sb_append(sb, ",");
    ja_key_int(sb, "trades", p->trades); sb_append(sb, ",");
    ja_key_int(sb, "wins", p->wins); sb_append(sb, ",");
    ja_key_int(sb, "losses", p->losses); sb_append(sb, ",");
    ja_key_num(sb, "gross_pnl", p->gross_pnl); sb_append(sb, ",");
    ja_key_num(sb, "net_pnl", p->net_pnl); sb_append(sb, ",");
    ja_key_num(sb, "fees_paid", p->fees_paid); sb_append(sb, ",");
    ja_key_num(sb, "ema_expectancy", p->ema_expectancy); sb_append(sb, ",");
    sb_append(sb, "\"arm_pulls\":[");
    for (int i = 0; i < 3; i++) sb_printf(sb, "%s%llu", i ? "," : "", (unsigned long long)p->arm_pulls[i]);
    sb_append(sb, "],\"regime_adj\":[");
    for (int i = 0; i < 4; i++) sb_printf(sb, "%s%.6g", i ? "," : "", p->regime_adj[i]);
    sb_append(sb, "]},");

    sb_append(sb, "\"comps\":[");
    for (int i = 0; i < COMP_COUNT; i++) sb_printf(sb, "%s%.6g", i ? "," : "", st->comps[i]);
    sb_append(sb, "],\"comp_labels\":[");
    for (int i = 0; i < COMP_COUNT; i++) { if (i) sb_append(sb, ","); ja_str(sb, g_comp_labels[asset][i]); }
    sb_append(sb, "],\"features\":[");
    for (int i = 0; i < 8; i++) sb_printf(sb, "%s%.6g", i ? "," : "", st->features[i]);
    sb_append(sb, "],");

    sb_append(sb, "\"position\":");
    emit_position(sb, G, asset, now);
    sb_append(sb, ",");
    sb_append(sb, "\"contracts\":[");
    if (asset >= ASSET_SPY) {
        emit_contract(sb, G, asset, 0, now);
        sb_append(sb, ",");
        emit_contract(sb, G, asset, 1, now);
    }
    sb_append(sb, "]}");
}

static void emit_lottery_obj(StrBuf *sb) {
    const LotteryResult *res = lottery_results_cached();
    sb_append(sb, "{\"disclaimer\":");
    sb_append_json_str(sb, lottery_disclaimer());
    sb_append(sb, ",\"games\":[");
    for (int g = 0; g < LOTTERY_GAMES; g++) {
        const LotteryResult *r = &res[g];
        if (g) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_str(sb, "id", r->id); sb_append(sb, ",");
        ja_key_str(sb, "name", r->name); sb_append(sb, ",");
        ja_key_str(sb, "algorithm", r->algorithm); sb_append(sb, ",");
        ja_key_str(sb, "draw_days", r->draw_days); sb_append(sb, ",");
        ja_key_str(sb, "draw_date", r->draw_date); sb_append(sb, ",");
        ja_key_str(sb, "special_name", r->special_name); sb_append(sb, ",");
        ja_key_int(sb, "main_min", r->main_min); sb_append(sb, ",");
        ja_key_int(sb, "main_max", r->main_max); sb_append(sb, ",");
        ja_key_int(sb, "special_min", r->special_min); sb_append(sb, ",");
        ja_key_int(sb, "special_max", r->special_max); sb_append(sb, ",");
        ja_key_int(sb, "n_lines", r->n_lines); sb_append(sb, ",");
        sb_printf(sb, "\"outcomes\":%lld,", r->outcomes);
        ja_key_num(sb, "ticket_cost", r->ticket_cost); sb_append(sb, ",");
        ja_key_num(sb, "total_cost", r->ticket_cost * r->n_lines); sb_append(sb, ",");
        ja_key_num(sb, "break_even_jackpot", r->break_even_jackpot); sb_append(sb, ",");
        sb_append(sb, "\"lines\":[");
        for (int i = 0; i < r->n_lines; i++) {
            if (i) sb_append(sb, ",");
            sb_append(sb, "{\"mains\":[");
            for (int j = 0; j < 5; j++) sb_printf(sb, "%s%d", j ? "," : "", r->lines[i].mains[j]);
            sb_append(sb, "],");
            ja_key_int(sb, "special", r->lines[i].special); sb_append(sb, ",");
            ja_key_int(sb, "index", r->lines[i].index);
            sb_append(sb, "}");
        }
        sb_append(sb, "]}");
    }
    sb_append(sb, "]}");
}

static void build_state_json(Engine *G, StrBuf *sb) {
    sb_init(sb);
    uint64_t now = now_ns();
    pthread_mutex_lock(&G->mu);
    engine_refresh_unrealized_locked(G);

    int total_trades = 0, wins = 0, losses = 0, c_trades = 0, c_wins = 0, o_trades = 0, o_wins = 0;
    double total_gross = 0, total_net = 0;
    double c_exp = 0, o_exp = 0;
    for (int a = 0; a < ASSET_COUNT; a++) {
        Position *p = &G->positions[a];
        if (p->status != POS_OPEN && p->status != POS_PENDING_EXIT) continue;
        if (a < 3) c_exp += p->qty * (asset_mid(&G->assets[a]) > 0 ? asset_mid(&G->assets[a]) : p->entry_price);
        else {
            const OptionContract *c = &G->options[a][p->option_slot];
            double m = 0;
            if (c->valid && strcmp(c->symbol, p->option_symbol) == 0 && c->bid > 0 && c->ask > 0) m = (c->bid + c->ask) * 0.5;
            else m = p->mark_price;
            o_exp += m * 100.0 * p->qty;
        }
    }
    for (int k = 0; k < G->trade_count; k++) {
        TradeRecord *t = &G->trades[k];
        total_trades++;
        total_gross += t->pnl_gross;
        total_net += t->pnl_net;
        if (t->pnl_net >= 0) wins++; else losses++;
        if (t->asset < 3) { c_trades++; if (t->pnl_net >= 0) c_wins++; }
        else { o_trades++; if (t->pnl_net >= 0) o_wins++; }
    }
    double c_unreal = engine_crypto_unrealized_locked(G);
    double o_unreal = engine_options_unrealized_locked(G);
    double crypto_eq = G->crypto_equity;
    double options_eq = G->options_equity;
    double total_eq = crypto_eq + options_eq;
    double initial_total = G->crypto_initial + G->options_initial;

    sb_append(sb, "{");
    ja_key_str(sb, "app", G->cfg->app_name); sb_append(sb, ",");
    ja_key_str(sb, "version", KESTREL_VERSION); sb_append(sb, ",");
    sb_printf(sb, "\"ts\":%llu,", (unsigned long long)now);
    ja_iso(sb, "ts_iso", now); sb_append(sb, ",");
    ja_key_num(sb, "uptime_s", (double)(now - G->started_ns) / 1e9); sb_append(sb, ",");
    ja_key_str(sb, "mode", G->cfg->trading_mode); sb_append(sb, ",");
    ja_key_str(sb, "engine_version", KESTREL_VERSION); sb_append(sb, ",");

    /* market */
    sb_append(sb, "\"market\":{");
    ja_key_bool(sb, "open", G->market_open); sb_append(sb, ",");
    ja_key_str(sb, "status", G->market_status); sb_append(sb, ",");
    ja_key_bool(sb, "clock_valid", G->clock_valid); sb_append(sb, ",");
    sb_printf(sb, "\"last_clock_ns\":%llu,", (unsigned long long)G->last_clock_ns);
    ja_iso(sb, "next_open_iso", G->next_open_ns); sb_append(sb, ",");
    ja_iso(sb, "next_close_iso", G->next_close_ns);
    sb_append(sb, "},");

    /* risk */
    sb_append(sb, "\"risk\":{");
    ja_key_num(sb, "multiplier", G->risk_multiplier); sb_append(sb, ",");
    ja_key_bool(sb, "halt_new_entries", G->halt_new_entries); sb_append(sb, ",");
    ja_key_str(sb, "halt_reason", G->halt_reason); sb_append(sb, ",");
    ja_key_num(sb, "max_crypto_exposure_pct", G->cfg->risk_crypto_max_exposure * 100.0); sb_append(sb, ",");
    ja_key_num(sb, "max_options_premium_pct", G->cfg->risk_options_max_premium * 100.0); sb_append(sb, ",");
    ja_key_num(sb, "daily_loss_limit_pct", G->cfg->risk_daily_loss_limit * 100.0); sb_append(sb, ",");
    ja_key_num(sb, "max_drawdown_pct", G->cfg->risk_max_drawdown * 100.0); sb_append(sb, ",");
    ja_key_int(sb, "max_contracts_per_pos", G->cfg->risk_max_contracts);
    sb_append(sb, "},");

    /* totals */
    sb_append(sb, "\"totals\":{");
    ja_key_num(sb, "initial_equity", initial_total); sb_append(sb, ",");
    ja_key_num(sb, "equity", total_eq); sb_append(sb, ",");
    ja_key_num(sb, "realized", G->crypto_realized + G->options_realized); sb_append(sb, ",");
    ja_key_num(sb, "unrealized", c_unreal + o_unreal); sb_append(sb, ",");
    ja_key_num(sb, "pnl_total", (crypto_eq - G->crypto_initial) + (options_eq - G->options_initial)); sb_append(sb, ",");
    ja_key_num(sb, "fees", G->crypto_fees + G->options_fees); sb_append(sb, ",");
    ja_key_num(sb, "gross_closed", total_gross); sb_append(sb, ",");
    ja_key_num(sb, "net_closed", total_net); sb_append(sb, ",");
    ja_key_int(sb, "trades", total_trades); sb_append(sb, ",");
    ja_key_int(sb, "wins", wins); sb_append(sb, ",");
    ja_key_int(sb, "losses", losses); sb_append(sb, ",");
    ja_key_num(sb, "win_rate", total_trades > 0 ? (double)wins / total_trades * 100.0 : 0.0); sb_append(sb, ",");
    ja_key_int(sb, "trade_seq", (long long)G->trade_seq);
    sb_append(sb, "},");

    /* sleeve summaries */
    sb_append(sb, "\"crypto\":{");
    ja_key_num(sb, "initial", G->crypto_initial); sb_append(sb, ",");
    ja_key_num(sb, "equity", crypto_eq); sb_append(sb, ",");
    ja_key_num(sb, "realized", G->crypto_realized); sb_append(sb, ",");
    ja_key_num(sb, "unrealized", c_unreal); sb_append(sb, ",");
    ja_key_num(sb, "fees", G->crypto_fees); sb_append(sb, ",");
    ja_key_num(sb, "peak", G->crypto_peak); sb_append(sb, ",");
    ja_key_num(sb, "day_start", G->crypto_day_start); sb_append(sb, ",");
    ja_key_num(sb, "exposure", c_exp); sb_append(sb, ",");
    ja_key_num(sb, "exposure_pct", crypto_eq > 0 ? c_exp / crypto_eq * 100.0 : 0.0); sb_append(sb, ",");
    ja_key_int(sb, "trades", c_trades); sb_append(sb, ",");
    ja_key_int(sb, "wins", c_wins); sb_append(sb, ",");
    ja_key_num(sb, "win_rate", c_trades > 0 ? (double)c_wins / c_trades * 100.0 : 0.0); sb_append(sb, ",");
    ja_key_str(sb, "venue", "Kraken Derivatives data + in-memory perp paper ledger");
    sb_append(sb, "},");

    sb_append(sb, "\"options\":{");
    ja_key_num(sb, "initial", G->options_initial); sb_append(sb, ",");
    ja_key_num(sb, "equity", options_eq); sb_append(sb, ",");
    ja_key_num(sb, "realized", G->options_realized); sb_append(sb, ",");
    ja_key_num(sb, "unrealized", o_unreal); sb_append(sb, ",");
    ja_key_num(sb, "fees", G->options_fees); sb_append(sb, ",");
    ja_key_num(sb, "peak", G->options_peak); sb_append(sb, ",");
    ja_key_num(sb, "day_start", G->options_day_start); sb_append(sb, ",");
    ja_key_num(sb, "exposure", o_exp); sb_append(sb, ",");
    ja_key_num(sb, "exposure_pct", options_eq > 0 ? o_exp / options_eq * 100.0 : 0.0); sb_append(sb, ",");
    ja_key_int(sb, "trades", o_trades); sb_append(sb, ",");
    ja_key_int(sb, "wins", o_wins); sb_append(sb, ",");
    ja_key_num(sb, "win_rate", o_trades > 0 ? (double)o_wins / o_trades * 100.0 : 0.0); sb_append(sb, ",");
    ja_key_str(sb, "venue", G->options_exec_note);
    sb_append(sb, "},");

    /* options account */
    sb_append(sb, "\"options_account\":{");
    ja_key_bool(sb, "ok", G->options_account_ok); sb_append(sb, ",");
    ja_key_str(sb, "status", G->options_account_status); sb_append(sb, ",");
    ja_key_str(sb, "execution", G->options_exec_alpaca ? "alpaca-paper" : "simulated"); sb_append(sb, ",");
    ja_key_str(sb, "execution_note", G->options_exec_note); sb_append(sb, ",");
    ja_key_str(sb, "feed", G->cfg->alpaca_options_feed); sb_append(sb, ",");
    ja_key_bool(sb, "data_ok", G->options_data_ok); sb_append(sb, ",");
    ja_key_num(sb, "broker_equity", G->options_broker_equity); sb_append(sb, ",");
    ja_key_num(sb, "buying_power", G->options_buying_power); sb_append(sb, ",");
    ja_key_num(sb, "options_buying_power", G->options_options_bp); sb_append(sb, ",");
    sb_printf(sb, "\"last_sync_ns\":%llu,", (unsigned long long)G->last_account_sync_ns);
    ja_iso(sb, "last_sync_iso", G->last_account_sync_ns);
    sb_append(sb, "},");

    /* AI state */
    sb_append(sb, "\"ai\":{");
    ja_key_bool(sb, "enabled", G->ai_enabled); sb_append(sb, ",");
    ja_key_bool(sb, "busy", G->ai_busy); sb_append(sb, ",");
    ja_key_str(sb, "status", G->ai_status); sb_append(sb, ",");
    ja_key_str(sb, "model", G->ai_model); sb_append(sb, ",");
    ja_key_int(sb, "runs", (long long)G->ai_runs); sb_append(sb, ",");
    ja_key_int(sb, "ok", (long long)G->ai_ok); sb_append(sb, ",");
    ja_key_int(sb, "errors", (long long)G->ai_errors); sb_append(sb, ",");
    sb_printf(sb, "\"last_strategist_ns\":%llu,\"last_risk_ns\":%llu,\"last_ok_ns\":%llu,",
              (unsigned long long)G->ai_last_strategist_ns, (unsigned long long)G->ai_last_risk_ns, (unsigned long long)G->ai_last_ok_ns);
    ja_iso(sb, "last_strategist_iso", G->ai_last_strategist_ns); sb_append(sb, ",");
    ja_iso(sb, "last_risk_iso", G->ai_last_risk_ns);
    sb_append(sb, "},");

    /* auto-tune / validation snapshot */
    {
        TuneMetrics tm;
        engine_tune_metrics_locked(G, &tm);
        double pf = tm.loss_sum < 0.0 ? tm.win_sum / (-tm.loss_sum) : (tm.win_sum > 0.0 ? 99.0 : 0.0);
        sb_append(sb, "\"tune\":{");
        ja_key_bool(sb, "active", G->tune_active); sb_append(sb, ",");
        ja_key_bool(sb, "pending", G->tune_pending); sb_append(sb, ",");
        ja_key_bool(sb, "passed", G->tune_passed); sb_append(sb, ",");
        ja_key_int(sb, "adjustments", G->tune_adjustments); sb_append(sb, ",");
        sb_printf(sb, "\"started_ns\":%llu,", (unsigned long long)G->tune_started_ns);
        ja_iso(sb, "started_iso", G->tune_started_ns); sb_append(sb, ",");
        ja_key_int(sb, "trades", tm.trades); sb_append(sb, ",");
        ja_key_int(sb, "wins", tm.wins); sb_append(sb, ",");
        ja_key_num(sb, "net", tm.net); sb_append(sb, ",");
        ja_key_num(sb, "gross_bps", tm.gross_bps); sb_append(sb, ",");
        ja_key_num(sb, "fee_bps", tm.fee_bps); sb_append(sb, ",");
        ja_key_num(sb, "net_bps", tm.net_bps); sb_append(sb, ",");
        ja_key_num(sb, "profit_factor", pf); sb_append(sb, ",");
        ja_key_bool(sb, "ai_frozen", !G->ai_enabled); sb_append(sb, ",");
        sb_append(sb, "\"assets\":[");
        for (int a = 0; a < 3; a++) {
            if (a) sb_append(sb, ",");
            sb_append(sb, "{");
            ja_key_str(sb, "asset", g_assets[a]); sb_append(sb, ",");
            ja_key_int(sb, "trades", tm.asset_trades[a]); sb_append(sb, ",");
            ja_key_int(sb, "wins", tm.asset_wins[a]); sb_append(sb, ",");
            ja_key_num(sb, "net", tm.asset_net[a]); sb_append(sb, ",");
            ja_key_num(sb, "net_bps", tm.asset_net_bps[a]); sb_append(sb, ",");
            ja_key_num(sb, "gross_bps", tm.asset_gross_bps[a]); sb_append(sb, ",");
            ja_key_num(sb, "fee_bps", tm.asset_fee_bps[a]);
            sb_append(sb, "}");
        }
        sb_append(sb, "]},");
    }

    /* lottery prediction reference tab */
    sb_append(sb, "\"lottery\":");
    emit_lottery_obj(sb);
    sb_append(sb, ",");

    /* latency/cost */
    sb_append(sb, "\"latency\":{");
    ja_key_num(sb, "engine_ema_us", G->latency_ema_us); sb_append(sb, ",");
    ja_key_num(sb, "engine_max_us", G->latency_max_us); sb_append(sb, ",");
    ja_key_int(sb, "decisions", (long long)(G->decisions[0] + G->decisions[1] + G->decisions[2] + G->decisions[3] + G->decisions[4])); sb_append(sb, ",");
    ja_key_int(sb, "signals", (long long)G->signals_emitted); sb_append(sb, ",");
    ja_key_int(sb, "orders", (long long)G->orders_sent);
    sb_append(sb, "},");

    sb_append(sb, "\"costs\":{");
    ja_key_num(sb, "crypto_fee_bps", G->cfg->crypto_fee_bps); sb_append(sb, ",");
    ja_key_num(sb, "crypto_slippage_bps", G->cfg->crypto_slippage_bps); sb_append(sb, ",");
    ja_key_num(sb, "crypto_roundtrip_bps", 2.0 * (G->cfg->crypto_fee_bps + G->cfg->crypto_slippage_bps)); sb_append(sb, ",");
    ja_key_num(sb, "option_fee_per_contract", G->cfg->option_fee_per_contract); sb_append(sb, ",");
    ja_key_num(sb, "option_slippage_per_contract", G->cfg->option_slippage_per_contract);
    sb_append(sb, "},");

    /* assets */
    sb_append(sb, "\"assets\":[");
    for (int a = 0; a < ASSET_COUNT; a++) {
        if (a) sb_append(sb, ",");
        emit_asset(sb, G, a, now);
    }
    sb_append(sb, "],");

    /* trades newest first */
    sb_append(sb, "\"trades\":[");
    int tn = G->trade_count < 150 ? G->trade_count : 150;
    for (int k = 0; k < tn; k++) {
        int idx = (G->trade_head - 1 - k + TRADES_MAX * 2) % TRADES_MAX;
        TradeRecord *t = &G->trades[idx];
        if (k) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "seq", (long long)t->seq); sb_append(sb, ",");
        ja_key_str(sb, "uid", t->uid); sb_append(sb, ",");
        ja_key_str(sb, "asset", t->asset_name); sb_append(sb, ",");
        ja_key_str(sb, "sleeve", t->asset < 3 ? "crypto" : "options"); sb_append(sb, ",");
        ja_key_str(sb, "venue", t->venue); sb_append(sb, ",");
        ja_key_str(sb, "strategy", t->strategy); sb_append(sb, ",");
        ja_key_str(sb, "agent", t->agent); sb_append(sb, ",");
        ja_key_str(sb, "side", t->side > 0 ? "LONG" : "SHORT"); sb_append(sb, ",");
        ja_key_num(sb, "qty", t->qty); sb_append(sb, ",");
        ja_key_num(sb, "entry_price", t->entry_price); sb_append(sb, ",");
        ja_key_num(sb, "exit_price", t->exit_price); sb_append(sb, ",");
        sb_printf(sb, "\"entry_ts\":%llu,\"exit_ts\":%llu,", (unsigned long long)t->entry_ns, (unsigned long long)t->exit_ns);
        ja_iso(sb, "entry_iso", t->entry_ns); sb_append(sb, ",");
        ja_iso(sb, "exit_iso", t->exit_ns); sb_append(sb, ",");
        ja_key_int(sb, "hold_ms", (long long)t->hold_ms); sb_append(sb, ",");
        ja_key_num(sb, "pnl_gross", t->pnl_gross); sb_append(sb, ",");
        ja_key_num(sb, "fees", t->fees); sb_append(sb, ",");
        ja_key_num(sb, "pnl_net", t->pnl_net); sb_append(sb, ",");
        ja_key_num(sb, "return_pct", t->return_pct); sb_append(sb, ",");
        ja_key_num(sb, "entry_score", t->entry_score); sb_append(sb, ",");
        ja_key_num(sb, "exit_score", t->exit_score); sb_append(sb, ",");
        ja_key_str(sb, "exit_reason", t->exit_reason); sb_append(sb, ",");
        ja_key_bool(sb, "probe", t->probe); sb_append(sb, ",");
        ja_key_str(sb, "option_symbol", t->option_symbol); sb_append(sb, ",");
        ja_key_num(sb, "entry_notional", t->entry_notional); sb_append(sb, ",");
        ja_key_int(sb, "regime", t->regime); sb_append(sb, ",");
        ja_key_int(sb, "arm", t->arm);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");

    /* signals */
    sb_append(sb, "\"signals\":[");
    int sn = G->signal_count < 120 ? G->signal_count : 120;
    for (int k = 0; k < sn; k++) {
        int idx = (G->signal_head - 1 - k + SIGNALS_MAX * 2) % SIGNALS_MAX;
        SignalLog *s = &G->signals[idx];
        if (k) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "seq", (long long)s->seq); sb_append(sb, ",");
        ja_key_int(sb, "asset_id", s->asset); sb_append(sb, ",");
        ja_key_str(sb, "asset", g_assets[s->asset]); sb_append(sb, ",");
        ja_key_str(sb, "agent", s->agent); sb_append(sb, ",");
        ja_key_str(sb, "indicator", s->indicator); sb_append(sb, ",");
        ja_key_num(sb, "score", s->score); sb_append(sb, ",");
        ja_key_num(sb, "threshold", s->threshold); sb_append(sb, ",");
        ja_key_num(sb, "edge_bps", s->edge_bps); sb_append(sb, ",");
        ja_key_num(sb, "cost_bps", s->cost_bps); sb_append(sb, ",");
        ja_key_str(sb, "action", action_str(s->action)); sb_append(sb, ",");
        ja_key_str(sb, "regime", s->regime); sb_append(sb, ",");
        ja_key_str(sb, "note", s->note); sb_append(sb, ",");
        sb_printf(sb, "\"ts\":%llu,", (unsigned long long)s->ts_ns);
        ja_iso(sb, "ts_iso", s->ts_ns);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");

    /* agents */
    sb_append(sb, "\"agents\":[");
    for (int i = 0; i < G->n_agents; i++) {
        Agent *a = &G->agents[i];
        if (i) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "id", a->id); sb_append(sb, ",");
        ja_key_str(sb, "name", a->name); sb_append(sb, ",");
        ja_key_str(sb, "role", a->role); sb_append(sb, ",");
        ja_key_str(sb, "kind", a->kind == AGENT_AI ? "ai" : "deterministic"); sb_append(sb, ",");
        ja_key_str(sb, "model", a->model); sb_append(sb, ",");
        ja_key_str(sb, "skills", a->skills); sb_append(sb, ",");
        ja_key_str(sb, "tools", a->tools); sb_append(sb, ",");
        ja_key_str(sb, "knowledge_ref", a->knowledge_ref); sb_append(sb, ",");
        ja_key_str(sb, "status", a->status); sb_append(sb, ",");
        sb_printf(sb, "\"runs\":%llu,\"decisions\":%llu,\"trades\":%ld,\"wins\":%ld,\"losses\":%ld,",
                  (unsigned long long)a->runs, (unsigned long long)a->decisions, a->trades, a->wins, a->losses);
        ja_key_num(sb, "gross_pnl", a->gross_pnl); sb_append(sb, ",");
        ja_key_num(sb, "net_pnl", a->net_pnl); sb_append(sb, ",");
        ja_key_num(sb, "fees", a->fees); sb_append(sb, ",");
        ja_key_num(sb, "avg_latency_us", a->avg_latency_us); sb_append(sb, ",");
        ja_key_num(sb, "last_latency_us", a->last_latency_us); sb_append(sb, ",");
        sb_printf(sb, "\"last_run_ns\":%llu,", (unsigned long long)a->last_run_ns);
        ja_iso(sb, "last_run_iso", a->last_run_ns); sb_append(sb, ",");
        ja_key_str(sb, "last_summary", a->last_summary); sb_append(sb, ",");
        ja_key_int(sb, "proposals", a->proposals); sb_append(sb, ",");
        ja_key_int(sb, "applied", a->applied); sb_append(sb, ",");
        ja_key_num(sb, "attributed_pnl", a->attributed_pnl); sb_append(sb, ",");
        sb_printf(sb, "\"attributed_trades\":%llu,", (unsigned long long)a->attributed_trades);
        ja_key_str(sb, "last_ai_action", a->last_ai_action); sb_append(sb, ",");
        sb_append(sb, "\"memory\":[");
        int mn = a->mem_count < 8 ? a->mem_count : 8;
        for (int k = 0; k < mn; k++) {
            int mi = (a->mem_head - 1 - k + AGENT_MEM_MAX * 4) % AGENT_MEM_MAX;
            MemEntry *m = &a->mem[mi];
            if (k) sb_append(sb, ",");
            sb_append(sb, "{");
            ja_key_str(sb, "kind", m->kind); sb_append(sb, ",");
            ja_key_str(sb, "content", m->content); sb_append(sb, ",");
            ja_key_num(sb, "importance", m->importance); sb_append(sb, ",");
            sb_printf(sb, "\"ts\":%llu,", (unsigned long long)m->ts_ns);
            ja_iso(sb, "ts_iso", m->ts_ns);
            sb_append(sb, "}");
        }
        sb_append(sb, "]}");
    }
    sb_append(sb, "],");

    /* reflections */
    sb_append(sb, "\"reflections\":[");
    int rn = G->refl_count < REFLECTIONS_MAX ? G->refl_count : REFLECTIONS_MAX;
    for (int k = 0; k < rn; k++) {
        int idx = (G->refl_head - 1 - k + REFLECTIONS_MAX * 2) % REFLECTIONS_MAX;
        Reflection *r = &G->reflections[idx];
        if (k) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "seq", (long long)r->seq); sb_append(sb, ",");
        ja_key_str(sb, "agent", r->agent); sb_append(sb, ",");
        ja_key_str(sb, "trigger", r->trigger); sb_append(sb, ",");
        ja_key_str(sb, "model", r->model); sb_append(sb, ",");
        ja_key_str(sb, "summary", r->summary); sb_append(sb, ",");
        ja_key_str(sb, "applied_text", r->applied_text); sb_append(sb, ",");
        ja_key_bool(sb, "ok", r->ok); sb_append(sb, ",");
        ja_key_bool(sb, "applied", r->applied); sb_append(sb, ",");
        ja_key_int(sb, "latency_ms", (long long)r->latency_ms); sb_append(sb, ",");
        sb_printf(sb, "\"ts\":%llu,", (unsigned long long)r->ts_ns);
        ja_iso(sb, "ts_iso", r->ts_ns);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");

    /* knowledge */
    sb_append(sb, "\"knowledge\":[");
    for (int i = 0; i < G->n_knowledge; i++) {
        KnowledgeItem *k = &G->knowledge[i];
        if (i) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "id", k->id); sb_append(sb, ",");
        ja_key_str(sb, "topic", k->topic); sb_append(sb, ",");
        ja_key_str(sb, "asset", k->asset); sb_append(sb, ",");
        ja_key_str(sb, "title", k->title); sb_append(sb, ",");
        ja_key_str(sb, "content", k->content); sb_append(sb, ",");
        ja_key_str(sb, "tags", k->tags); sb_append(sb, ",");
        ja_key_num(sb, "importance", k->importance);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");

    /* alerts newest first */
    int unack = 0;
    for (int i = 0; i < G->alert_count; i++) if (!G->alerts[i].acknowledged) unack++;
    sb_append(sb, "\"alerts\":[");
    int an = G->alert_count < ALERTS_MAX ? G->alert_count : ALERTS_MAX;
    for (int k = 0; k < an; k++) {
        int idx = (G->alert_head - 1 - k + ALERTS_MAX * 2) % ALERTS_MAX;
        Alert *a = &G->alerts[idx];
        if (k) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "seq", (long long)a->seq); sb_append(sb, ",");
        ja_key_str(sb, "severity", a->severity); sb_append(sb, ",");
        ja_key_str(sb, "source", a->source); sb_append(sb, ",");
        ja_key_str(sb, "title", a->title); sb_append(sb, ",");
        ja_key_str(sb, "message", a->message); sb_append(sb, ",");
        ja_key_bool(sb, "acknowledged", a->acknowledged); sb_append(sb, ",");
        sb_printf(sb, "\"ts\":%llu,", (unsigned long long)a->ts_ns);
        ja_iso(sb, "ts_iso", a->ts_ns);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");
    sb_printf(sb, "\"alerts_unack\":%d,", unack);

    /* feeds */
    sb_append(sb, "\"feeds\":[");
    for (int i = 0; i < G->n_feeds; i++) {
        FeedStatus *f = &G->feeds[i];
        if (i) sb_append(sb, ",");
        sb_append(sb, "{");
        ja_key_int(sb, "id", i); sb_append(sb, ",");
        ja_key_str(sb, "name", f->name); sb_append(sb, ",");
        ja_key_str(sb, "short", feed_name(i)); sb_append(sb, ",");
        ja_key_str(sb, "url", f->url); sb_append(sb, ",");
        ja_key_bool(sb, "connected", f->connected); sb_append(sb, ",");
        ja_key_bool(sb, "ever_connected", f->ever_connected); sb_append(sb, ",");
        sb_printf(sb, "\"msg_count\":%llu,\"reconnects\":%d,", (unsigned long long)f->msg_count, f->reconnects);
        sb_printf(sb, "\"last_msg_ns\":%llu,\"last_connect_ns\":%llu,", (unsigned long long)f->last_msg_ns, (unsigned long long)f->last_connect_ns);
        ja_key_num(sb, "last_msg_age_s", f->last_msg_ns && now > f->last_msg_ns ? (double)(now - f->last_msg_ns) / 1e9 : 0); sb_append(sb, ",");
        ja_key_str(sb, "last_error", f->last_error); sb_append(sb, ",");
        ja_key_str(sb, "subscriptions", f->subscriptions);
        sb_append(sb, "}");
    }
    sb_append(sb, "],");

    /* equity curve (latest 300 points, chronological) */
    sb_append(sb, "\"equity_curve\":[");
    int ec = G->eq_count;
    int start_k = ec > 300 ? ec - 300 : 0;
    int eq_oldest = (G->eq_head - ec + EQUITY_HIST_MAX * 4) % EQUITY_HIST_MAX;
    for (int k = start_k; k < ec; k++) {
        int idx = (eq_oldest + k) % EQUITY_HIST_MAX;
        EquityPoint *e = &G->equity[idx];
        if (k > start_k) sb_append(sb, ",");
        sb_append(sb, "{");
        sb_printf(sb, "\"ts\":%llu,", (unsigned long long)e->ts_ns);
        ja_iso(sb, "ts_iso", e->ts_ns); sb_append(sb, ",");
        ja_key_num(sb, "crypto", e->crypto_equity); sb_append(sb, ",");
        ja_key_num(sb, "options", e->options_equity); sb_append(sb, ",");
        ja_key_num(sb, "total", e->total_equity); sb_append(sb, ",");
        ja_key_num(sb, "exposure", e->exposure); sb_append(sb, ",");
        ja_key_num(sb, "fees", e->fees);
        sb_append(sb, "}");
    }
    sb_append(sb, "]");

    sb_append(sb, "}");
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* HTTP server                                                         */
/* ------------------------------------------------------------------ */

static int send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void send_response(int fd, int status, const char *ctype, const char *body, size_t len) {
    char hdr[512];
    const char *st = status == 200 ? "OK" : (status == 400 ? "Bad Request" : (status == 404 ? "Not Found" : (status == 405 ? "Method Not Allowed" : "Error")));
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, st, ctype, len);
    send_all(fd, hdr, (size_t)n);
    if (len > 0) send_all(fd, body, len);
}

static void send_json_str(int fd, int status, const char *json) {
    send_response(fd, status, "application/json; charset=utf-8", json, strlen(json));
}

static char *read_web_file(const char *path, size_t *out_len) {
    char full[512];
    if (strcmp(path, "/") == 0) path = "/index.html";
    const char *name = path[0] == '/' ? path + 1 : path;
    /* allow only simple names in web/ */
    if (strstr(name, "..") || strchr(name, '/')) return NULL;
    snprintf(full, sizeof(full), "web/%s", name);
    FILE *f = fopen(full, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 4 * 1024 * 1024) { fclose(f); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    *out_len = n;
    return buf;
}

static void handle_http(int fd, Engine *G) {
    struct timeval tv = { .tv_sec = 4, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[16384];
    size_t have = 0;
    char *hend = NULL;
    while (!hend && have < sizeof(buf) - 1) {
        ssize_t n = recv(fd, buf + have, sizeof(buf) - 1 - have, 0);
        if (n <= 0) break;
        have += (size_t)n;
        buf[have] = '\0';
        hend = strstr(buf, "\r\n\r\n");
    }
    if (!hend) return;
    char method[16] = "", path[512] = "";
    sscanf(buf, "%15s %511s", method, path);
    char *qs = strchr(path, '?');
    if (qs) *qs = '\0';
    size_t header_len = (size_t)(hend - buf) + 4;
    size_t content_len = 0;
    char *cl = strcasestr(buf, "\r\nContent-Length:");
    if (cl && cl < hend) content_len = (size_t)strtoul(cl + 17, NULL, 10);
    if (content_len > 8192) content_len = 8192;
    while (have < header_len + content_len && have < sizeof(buf) - 1) {
        ssize_t n = recv(fd, buf + have, sizeof(buf) - 1 - have, 0);
        if (n <= 0) break;
        have += (size_t)n;
        buf[have] = '\0';
    }

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/api/state") == 0) {
            StrBuf sb;
            build_state_json(G, &sb);
            send_response(fd, 200, "application/json; charset=utf-8", sb.data ? sb.data : "{}", sb.len ? sb.len : 2);
            sb_free(&sb);
            return;
        }
        if (strcmp(path, "/api/lottery") == 0) {
            StrBuf sb;
            sb_init(&sb);
            emit_lottery_obj(&sb);
            send_response(fd, 200, "application/json; charset=utf-8", sb.data ? sb.data : "{}", sb.len ? sb.len : 2);
            sb_free(&sb);
            return;
        }
        if (strcmp(path, "/api/health") == 0) {
            char body[512];
            int dbok = db_is_connected();
            snprintf(body, sizeof(body),
                     "{\"ok\":true,\"app\":\"%s\",\"version\":\"%s\",\"db_connected\":%s,\"market_open\":%s,\"ai_busy\":%s}",
                     G->cfg->app_name, KESTREL_VERSION, dbok ? "true" : "false",
                     G->market_open ? "true" : "false", G->ai_busy ? "true" : "false");
            send_json_str(fd, 200, body);
            return;
        }
        size_t flen = 0;
        char *file = read_web_file(path, &flen);
        if (!file) { send_json_str(fd, 404, "{\"error\":\"not found\"}"); return; }
        const char *ctype = "application/octet-stream";
        if (strstr(path, ".html") || strcmp(path, "/") == 0) ctype = "text/html; charset=utf-8";
        else if (strstr(path, ".css")) ctype = "text/css; charset=utf-8";
        else if (strstr(path, ".js")) ctype = "application/javascript; charset=utf-8";
        else if (strstr(path, ".svg")) ctype = "image/svg+xml";
        send_response(fd, 200, ctype, file, flen);
        free(file);
        return;
    }
    if (strcmp(method, "POST") == 0) {
        if (strcmp(path, "/api/ai/reflect") == 0) {
            int rc = ai_request_reflection(G, "ai-DEEPSEEK-STRATEGIST", "manual");
            send_json_str(fd, rc == 0 ? 200 : 503, rc == 0 ? "{\"ok\":true,\"queued\":true,\"agent\":\"ai-DEEPSEEK-STRATEGIST\"}" : "{\"ok\":false,\"error\":\"AI worker unavailable\"}");
            return;
        }
        if (strcmp(path, "/api/ai/risk") == 0) {
            int rc = ai_request_reflection(G, "ai-DEEPSEEK-RISK", "manual");
            send_json_str(fd, rc == 0 ? 200 : 503, rc == 0 ? "{\"ok\":true,\"queued\":true,\"agent\":\"ai-DEEPSEEK-RISK\"}" : "{\"ok\":false,\"error\":\"AI worker unavailable\"}");
            return;
        }
        if (strcmp(path, "/api/alerts/ack") == 0) {
            pthread_mutex_lock(&G->mu);
            for (int i = 0; i < ALERTS_MAX; i++) G->alerts[i].acknowledged = 1;
            pthread_mutex_unlock(&G->mu);
            send_json_str(fd, 200, "{\"ok\":true}");
            return;
        }
        if (strcmp(path, "/api/tune/apply") == 0) {
            pthread_mutex_lock(&G->mu);
            int rc = engine_tune_apply_locked(G);
            pthread_mutex_unlock(&G->mu);
            if (rc == 0)
                send_json_str(fd, 200, "{\"ok\":true,\"preset\":\"conservative_validation\",\"baseline_started\":true,\"ai_frozen\":true}");
            else if (rc == 1)
                send_json_str(fd, 200, "{\"ok\":true,\"pending\":true,\"message\":\"New entries paused; preset will apply when positions are flat.\"}");
            else
                send_json_str(fd, 500, "{\"ok\":false,\"error\":\"failed to queue or apply preset\"}");
            return;
        }
        if (strcmp(path, "/api/tune/freeze") == 0) {
            pthread_mutex_lock(&G->mu);
            engine_tune_set_ai_locked(G, 0);
            pthread_mutex_unlock(&G->mu);
            send_json_str(fd, 200, "{\"ok\":true,\"ai_enabled\":false}");
            return;
        }
        if (strcmp(path, "/api/tune/resume") == 0) {
            pthread_mutex_lock(&G->mu);
            engine_tune_set_ai_locked(G, 1);
            pthread_mutex_unlock(&G->mu);
            send_json_str(fd, 200, "{\"ok\":true,\"ai_enabled\":true,\"reflect_interval_sec\":1800,\"risk_interval_sec\":900}");
            return;
        }
        if (strcmp(path, "/api/tune/stop") == 0) {
            pthread_mutex_lock(&G->mu);
            engine_tune_stop_locked(G);
            pthread_mutex_unlock(&G->mu);
            send_json_str(fd, 200, "{\"ok\":true,\"tune_active\":false}");
            return;
        }
        send_json_str(fd, 404, "{\"error\":\"unknown endpoint\"}");
        return;
    }
    send_json_str(fd, 405, "{\"error\":\"method not allowed\"}");
}

static void *server_thread_fn(void *arg) {
    Engine *G = (Engine *)arg;
    while (!g_srv_stop && !G->shutting_down) {
        struct pollfd p = { .fd = g_srv_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&p, 1, 300);
        if (pr <= 0) continue;
        int cfd = accept(g_srv_fd, NULL, NULL);
        if (cfd < 0) continue;
        int one = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        handle_http(cfd, G);
        close(cfd);
    }
    return NULL;
}

int server_start(Engine *G) {
    g_srv_engine = G;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { LOGE("dashboard socket failed: %s", strerror(errno)); return -1; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)G->cfg->port);
    if (strcmp(G->cfg->bind_addr, "0.0.0.0") == 0) addr.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, G->cfg->bind_addr, &addr.sin_addr) != 1) addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        LOGE("dashboard bind %s:%d failed: %s", G->cfg->bind_addr, G->cfg->port, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, 64) != 0) { LOGE("dashboard listen failed: %s", strerror(errno)); close(fd); return -1; }
    g_srv_fd = fd;
    g_srv_stop = 0;
    if (pthread_create(&g_srv_thread, NULL, server_thread_fn, G) != 0) {
        LOGE("dashboard thread start failed");
        close(fd);
        g_srv_fd = -1;
        return -1;
    }
    LOGI("dashboard listening on http://%s:%d", G->cfg->bind_addr, G->cfg->port);
    return 0;
}

void server_stop(void) {
    g_srv_stop = 1;
    if (g_srv_fd >= 0) { shutdown(g_srv_fd, SHUT_RDWR); close(g_srv_fd); g_srv_fd = -1; }
}
