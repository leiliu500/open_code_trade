#include "engine.h"
#include "strategy.h"
#include "agents.h"
#include "db.h"
#include "http.h"
#include "json.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>

/* ------------------------------------------------------------------ */
/* Option execution worker (asynchronous, never holds engine lock)    */
/* ------------------------------------------------------------------ */

#define EXEC_QMAX 64

static pthread_mutex_t w_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t w_cv = PTHREAD_COND_INITIALIZER;
static ExecRequest w_q[EXEC_QMAX];
static int w_head = 0, w_tail = 0, w_count = 0;
static int w_running = 0, w_stop = 0;
static pthread_t w_thread;
static Engine *w_engine = NULL;

static void enqueue_exec(Engine *G, const ExecRequest *r) {
    (void)G;
    pthread_mutex_lock(&w_mu);
    if (w_count >= EXEC_QMAX) {
        pthread_mutex_unlock(&w_mu);
        LOGE("option exec queue full; dropping request");
        return;
    }
    w_q[w_tail] = *r;
    w_tail = (w_tail + 1) % EXEC_QMAX;
    w_count++;
    pthread_cond_signal(&w_cv);
    pthread_mutex_unlock(&w_mu);
}

static int pop_exec(ExecRequest *out) {
    pthread_mutex_lock(&w_mu);
    while (w_count == 0 && !w_stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_cond_timedwait(&w_cv, &w_mu, &ts);
    }
    if (w_count == 0) {
        pthread_mutex_unlock(&w_mu);
        return 0;
    }
    *out = w_q[w_head];
    w_head = (w_head + 1) % EXEC_QMAX;
    w_count--;
    pthread_mutex_unlock(&w_mu);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Forward declarations                                                */
/* ------------------------------------------------------------------ */

static void alert_add_locked(Engine *G, const char *severity, const char *source,
                             const char *title, const char *fmt, ...);
static void record_trade_locked(Engine *G, int asset, Position *pos, const TradeRecord *tr,
                                double entry_threshold);
static void signal_log_locked(Engine *G, int asset, int action, double threshold,
                              double edge_bps, double cost_bps, const char *note, int force_db);
static void eval_crypto_locked(Engine *G, int asset, uint64_t now);
static void eval_option_locked(Engine *G, int asset, uint64_t now);
static void risk_update_locked(Engine *G, uint64_t now);

static const char *g_assets[ASSET_COUNT] = {"BTC", "ETH", "SOL", "SPY", "QQQ"};
static const char *g_venues[ASSET_COUNT] = {
    "Kraken Perps (in-memory paper)", "Kraken Perps (in-memory paper)", "Kraken Perps (in-memory paper)",
    "Alpaca Options (paper)", "Alpaca Options (paper)"
};
static const char *g_indicators[ASSET_COUNT] = {
    "Pulse Cascade Momentum (PCM)", "Flow Compression Oscillator (FCO)",
    "Velocity Shock Ladder (VSL)", "Gamma Pin Drift (GPD)", "Nasdaq Thrust Convexity (NTC)"
};
static const char *g_ind_short[ASSET_COUNT] = {"PCM", "FCO", "VSL", "GPD", "NTC"};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static double arm_scale(int arm) {
    if (arm == 0) return 0.65;
    if (arm == 2) return 1.35;
    return 1.0;
}

static void utc_day(char *out, size_t n, uint64_t ns) {
    time_t t = (time_t)(ns / 1000000000ULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%d", &tm);
}

static int is_crypto_asset(int asset) { return asset >= ASSET_BTC && asset <= ASSET_SOL; }

static void asset_market(const AssetInfo *ai, double *bid, double *ask, double *mid) {
    double b = ai->bid, a = ai->ask, m = 0.0;
    if (b > 0 && a > 0 && a >= b) m = (b + a) * 0.5;
    else if (ai->last > 0) { m = ai->last; if (b <= 0) b = m; if (a <= 0) a = m; }
    else if (ai->mark > 0) { m = ai->mark; if (b <= 0) b = m; if (a <= 0) a = m; }
    if (b <= 0) b = m;
    if (a <= 0) a = m;
    *bid = b; *ask = a; *mid = m;
}

static int probe_due(Engine *G, const Policy *p, uint64_t now) {
    double now_s = (double)now / 1e9;
    double since = now_s - p->last_trade_ns;
    double since_start = now_s - (double)G->started_ns / 1e9;
    double idle = p->last_trade_ns > 0.0 ? since : since_start;
    return idle >= p->probe_after_s * 0.70;
}

/* ------------------------------------------------------------------ */
/* Alert / signal / trade ledgers                                      */
/* ------------------------------------------------------------------ */

static void alert_add_locked(Engine *G, const char *severity, const char *source,
                             const char *title, const char *fmt, ...) {
    Alert *a = &G->alerts[G->alert_head];
    memset(a, 0, sizeof(*a));
    a->ts_ns = now_ns();
    a->seq = ++G->alert_seq;
    snprintf(a->severity, sizeof(a->severity), "%s", severity ? severity : "info");
    snprintf(a->source, sizeof(a->source), "%s", source ? source : "engine");
    snprintf(a->title, sizeof(a->title), "%s", title ? title : "");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->message, sizeof(a->message), fmt ? fmt : "", ap);
    va_end(ap);
    G->alert_head = (G->alert_head + 1) % ALERTS_MAX;
    if (G->alert_count < ALERTS_MAX) G->alert_count++;
    db_save_alert(a);
    LOGI("[alert:%s] %s - %s", a->severity, a->title, a->message);
}

void engine_alert(Engine *G, const char *severity, const char *source, const char *title, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&G->mu);
    alert_add_locked(G, severity, source, title, "%s", msg);
    pthread_mutex_unlock(&G->mu);
}

void engine_alert_locked(Engine *G, const char *severity, const char *source, const char *title, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    alert_add_locked(G, severity, source, title, "%s", msg);
}

static void signal_log_locked(Engine *G, int asset, int action, double threshold,
                              double edge_bps, double cost_bps, const char *note, int force_db) {
    if (asset < 0 || asset >= ASSET_COUNT) return;
    StrategyState *st = &G->states[asset];
    Policy *p = &G->policies[asset];
    uint64_t now = now_ns();
    int interesting = action != ACT_HOLD || fabs(st->last_score) >= 0.5 * fmax(threshold, 0.01);
    if (!interesting && !force_db) return;
    if (!force_db && now - st->last_signal_ns < 3000000000ULL) return;
    st->last_signal_ns = now;
    SignalLog *s = &G->signals[G->signal_head];
    memset(s, 0, sizeof(*s));
    s->ts_ns = now;
    s->seq = ++G->signal_seq;
    s->asset = asset;
    Agent *ag = agent_for_asset(G, asset);
    snprintf(s->agent, sizeof(s->agent), "%s", ag ? ag->name : "det");
    snprintf(s->indicator, sizeof(s->indicator), "%s", p->strategy_name);
    s->score = st->last_score;
    s->threshold = threshold;
    s->edge_bps = edge_bps;
    s->cost_bps = cost_bps;
    s->action = action;
    snprintf(s->regime, sizeof(s->regime), "%s", st->regime_name);
    for (int i = 0; i < COMP_COUNT; i++) s->comps[i] = st->comps[i];
    for (int i = 0; i < 8; i++) s->features[i] = st->features[i];
    snprintf(s->note, sizeof(s->note), "%s", note ? note : "");
    G->signal_head = (G->signal_head + 1) % SIGNALS_MAX;
    if (G->signal_count < SIGNALS_MAX) G->signal_count++;
    G->signals_emitted++;
    int db_due = force_db || (action != ACT_HOLD);
    if (db_due) db_save_signal(asset, s, p->strategy_name, note);
}

static void log_paper_order_locked(Engine *G, int asset, const char *trade_uid, int is_entry,
                                   double qty, double fill_price, const char *status, const char *raw) {
    (void)G;
    char ouid[48];
    gen_uid(ouid, sizeof(ouid), "ord");
    const char *sym = g_assets[asset];
    if (asset >= 0 && asset < ASSET_COUNT && is_crypto_asset(asset)) sym = G->assets[asset].stream_symbol;
    else if (asset >= 0 && asset < ASSET_COUNT) {
        Position *p = &G->positions[asset];
        if (p->option_symbol[0]) sym = p->option_symbol;
    }
    const char *side;
    if (is_crypto_asset(asset)) {
        const Position *p = &G->positions[asset];
        side = is_entry ? (p->side > 0 ? "buy" : "sell") : (p->side > 0 ? "sell" : "buy");
    } else {
        side = is_entry ? "buy" : "sell";
    }
    db_save_order(ouid, trade_uid, asset, g_venues[asset], sym, side, qty, "market",
                  fill_price, status, strcmp(status, "FILLED") == 0 ? qty : 0.0,
                  fill_price, NULL, now_ns(), raw ? raw : "{}");
}

static void record_trade_locked(Engine *G, int asset, Position *pos, const TradeRecord *tr,
                                double entry_threshold) {
    TradeRecord *slot = &G->trades[G->trade_head];
    *slot = *tr;
    slot->seq = ++G->trade_seq;
    G->trade_head = (G->trade_head + 1) % TRADES_MAX;
    if (G->trade_count < TRADES_MAX) G->trade_count++;
    G->trades_count[asset]++;

    Agent *ag = agent_for_asset(G, asset);
    agents_attribute_trade(G, asset, tr);
    Policy *p = &G->policies[asset];
    strategy_apply_completed_trade(asset, p, tr->pnl_net, tr->pnl_gross, tr->fees, tr->return_pct,
                                   tr->entry_notional, tr->entry_comps, tr->arm, tr->regime, now_ns());
    if (ag) {
        char note[200];
        snprintf(note, sizeof(note), "Closed %s %s net=$%.2f (%.2f%%) exit=%s threshold=%.3f",
                 tr->asset_name, tr->side > 0 ? "LONG" : "SHORT", tr->pnl_net, tr->return_pct,
                 tr->exit_reason, p->threshold);
        agent_memory_push(G, ag, "trade-close", note, tr->pnl_net >= 0 ? 0.8 : 0.65);
    }
    db_save_trade(tr, entry_threshold);
    db_save_policy(asset, p);
    G->last_policy_save_ns = now_ns();

    double notional = tr->entry_notional > 1.0 ? tr->entry_notional : 1.0;
    alert_add_locked(G, tr->pnl_net >= 0.0 ? "success" : "warning",
                     tr->agent, tr->pnl_net >= 0.0 ? "Trade closed in profit" : "Trade closed at a loss",
                     "%s %s %s qty=%.6g entry=%.6g exit=%.6g net=$%.2f (%.2f%%, %.1f bps on $%.0f) reason=%s",
                     tr->asset_name, tr->side > 0 ? "LONG" : "SHORT", tr->asset_name,
                     tr->qty, tr->entry_price, tr->exit_price, tr->pnl_net, tr->return_pct,
                     tr->pnl_net / notional * 10000.0, notional, tr->exit_reason);
    (void)pos;
}

/* ------------------------------------------------------------------ */
/* Option execution finalization (called with engine lock held)       */
/* ------------------------------------------------------------------ */

static void option_entry_finalize_locked(Engine *G, int asset, int ok, double fill_price,
                                         double fill_qty, const char *broker_id, const char *raw,
                                         const char *err) {
    Position *pos = &G->positions[asset];
    Policy *p = &G->policies[asset];
    if (pos->status != POS_PENDING_ENTRY) return;
    uint64_t now = now_ns();
    if (!ok || fill_qty <= 0.0 || fill_price <= 0.0) {
        char msg[192];
        snprintf(msg, sizeof(msg), "%s option entry failed: %s", g_assets[asset], err && *err ? err : "no fill");
        char sym[40], planned_uid[48];
        double planned_qty = pos->qty, planned_limit = pos->pending_limit;
        snprintf(sym, sizeof(sym), "%s", pos->option_symbol);
        snprintf(planned_uid, sizeof(planned_uid), "%s", pos->trade_uid);
        pos->status = POS_FLAT;
        memset(pos->option_symbol, 0, sizeof(pos->option_symbol));
        p->last_trade_ns = (double)now / 1e9;
        snprintf(G->states[asset].block_reason, sizeof(G->states[asset].block_reason), "option entry not filled");
        alert_add_locked(G, "warning", "det-EXEC", "Option entry not filled", "%s", msg);
        char ouid[48];
        gen_uid(ouid, sizeof(ouid), "ord");
        db_save_order(ouid, planned_uid, asset, "Alpaca Options (paper)", sym,
                      "buy", planned_qty, "limit", planned_limit, "REJECTED", 0, 0, NULL, now, raw ? raw : "{}");
        return;
    }
    double qty = fill_qty;
    pos->qty = qty;
    pos->qty_filled = qty;
    pos->entry_price = fill_price;
    pos->mark_price = fill_price;
    pos->notional = fill_price * 100.0 * qty;
    pos->fees_entry = qty * (G->cfg->option_fee_per_contract + G->cfg->option_slippage_per_contract);
    pos->fees_entry = fmax(0.0, pos->fees_entry);
    pos->risk_amount = pos->notional * p->opt_sl_pct;
    pos->target_price = fill_price * (1.0 + p->opt_tp_pct);
    pos->stop_price = fill_price * (1.0 - p->opt_sl_pct);
    pos->best_price = fill_price;
    pos->trail_price = 0.0;
    pos->open_ns = now;
    pos->last_mark_ns = now;
    pos->unrealized = -pos->fees_entry;
    pos->side = 1;
    pos->status = POS_OPEN;
    pos->pending_limit = 0.0;
    pos->pending_since_ns = 0;
    pos->qty_filled = qty;
    if (broker_id) snprintf(pos->broker_order_id, sizeof(pos->broker_order_id), "%s", broker_id);
    G->orders_sent++;
    char ouid[48];
    gen_uid(ouid, sizeof(ouid), "ord");
    db_save_order(ouid, pos->trade_uid, asset, "Alpaca Options (paper)", pos->option_symbol,
                  "buy", qty, "limit", pos->pending_limit > 0 ? pos->pending_limit : fill_price,
                  "FILLED", qty, fill_price, broker_id, now, raw ? raw : "{}");
    alert_add_locked(G, "info", "det-EXEC", "Option entry filled",
                     "%s %s x%.0f @ $%.2f (limit) cost=$%.2f delta=%.2f",
                     g_assets[asset], pos->option_symbol, qty, fill_price, pos->notional, pos->entry_opt_delta);
}

static void option_exit_finalize_locked(Engine *G, int asset, int ok, double fill_price,
                                        double fill_qty, const char *broker_id, const char *raw,
                                        const char *err) {
    Position *pos = &G->positions[asset];
    if (pos->status != POS_PENDING_EXIT) return;
    uint64_t now = now_ns();
    if (!ok || fill_qty <= 0.0 || fill_price <= 0.0) {
        pos->status = POS_OPEN;
        pos->exit_retry_ns = now + 5000000000ULL;
        alert_add_locked(G, "warning", "det-EXEC", "Option exit not filled",
                         "%s %s exit order failed: %s", g_assets[asset], pos->option_symbol,
                         err && *err ? err : "no fill");
        return;
    }
    double qty = fmin(fill_qty, pos->qty);
    double fee_exit = qty * (G->cfg->option_fee_per_contract + G->cfg->option_slippage_per_contract);
    fee_exit = fmax(0.0, fee_exit);
    double entry_fee_alloc = pos->fees_entry * (qty / (pos->qty > 0 ? pos->qty : 1.0));
    double gross = (fill_price - pos->entry_price) * 100.0 * qty * (pos->side >= 0 ? 1.0 : -1.0);
    double fees = entry_fee_alloc + fee_exit;
    double net = gross - fees;
    double entry_notional = pos->entry_price * 100.0 * qty;

    TradeRecord tr;
    memset(&tr, 0, sizeof(tr));
    snprintf(tr.uid, sizeof(tr.uid), "%s", pos->trade_uid);
    tr.asset = asset;
    snprintf(tr.asset_name, sizeof(tr.asset_name), "%s", g_assets[asset]);
    snprintf(tr.venue, sizeof(tr.venue), "%s", g_venues[asset]);
    snprintf(tr.strategy, sizeof(tr.strategy), "%s", pos->strategy);
    snprintf(tr.agent, sizeof(tr.agent), "%s", pos->agent);
    tr.side = pos->side;
    tr.qty = qty;
    tr.entry_price = pos->entry_price;
    tr.exit_price = fill_price;
    tr.entry_ns = pos->open_ns;
    tr.exit_ns = now;
    tr.hold_ms = pos->open_ns && now > pos->open_ns ? (now - pos->open_ns) / 1000000ULL : 0;
    tr.pnl_gross = gross;
    tr.fees = fees;
    tr.pnl_net = net;
    tr.return_pct = entry_notional > 0 ? net / entry_notional * 100.0 : 0.0;
    tr.entry_score = pos->entry_score;
    tr.exit_score = pos->exit_score;
    snprintf(tr.exit_reason, sizeof(tr.exit_reason), "%s", pos->exit_reason);
    tr.probe = pos->probe;
    snprintf(tr.option_symbol, sizeof(tr.option_symbol), "%s", pos->option_symbol);
    tr.entry_notional = entry_notional;
    for (int i = 0; i < COMP_COUNT; i++) tr.entry_comps[i] = pos->entry_comps[i];
    tr.arm = pos->arm;
    tr.regime = pos->regime;
    tr.param_epoch = pos->param_epoch;

    G->options_realized += net;
    G->options_fees += fees;
    G->options_equity = G->options_initial + G->options_realized;
    record_trade_locked(G, asset, pos, &tr, pos->entry_threshold);

    char ouid[48];
    gen_uid(ouid, sizeof(ouid), "ord");
    db_save_order(ouid, pos->trade_uid, asset, "Alpaca Options (paper)", pos->option_symbol,
                  "sell", qty, "limit", fill_price, "FILLED", qty, fill_price, broker_id, now,
                  raw ? raw : "{}");

    if (qty + 1e-9 < pos->qty) {
        pos->qty -= qty;
        pos->fees_entry -= entry_fee_alloc;
        pos->status = POS_OPEN;
        pos->exit_retry_ns = 0;
    } else {
        memset(pos, 0, sizeof(*pos));
        pos->status = POS_FLAT;
    }
}

/* Called by worker after network interaction completes. Takes engine lock. */
static void option_exec_result(Engine *G, const ExecRequest *r, int ok, double fill_price,
                               double fill_qty, const char *broker_id, const char *raw,
                               const char *err) {
    pthread_mutex_lock(&G->mu);
    if (r->is_entry) option_entry_finalize_locked(G, r->asset, ok, fill_price, fill_qty, broker_id, raw, err);
    else option_exit_finalize_locked(G, r->asset, ok, fill_price, fill_qty, broker_id, raw, err);
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* Alpaca REST order execution (worker thread)                         */
/* ------------------------------------------------------------------ */

static void alpaca_auth_headers(Engine *G, char *buf, size_t cap) {
    snprintf(buf, cap,
             "APCA-API-KEY-ID: %s\r\nAPCA-API-SECRET-KEY: %s\r\nContent-Type: application/json\r\n",
             G->cfg->alpaca_key, G->cfg->alpaca_secret);
}

static double json_num_str(const JDOM *d, const JNode *o, const char *key, double def) {
    const JNode *n = jget(d, o, key);
    if (!n) return def;
    if (n->type == J_NUM) return n->num;
    if (n->type == J_STR) return atof(n->str ? n->str : "");
    return def;
}

static void parse_order_fields(const char *body, char *id_out, size_t idcap, char *status_out, size_t scap,
                               double *filled_qty, double *avg_price, const char *limit_fallback,
                               double def_price) {
    id_out[0] = '\0'; status_out[0] = '\0'; *filled_qty = 0.0; *avg_price = 0.0;
    if (!body) return;
    size_t len = strlen(body);
    char *buf = malloc(len + 1);
    if (!buf) return;
    memcpy(buf, body, len + 1);
    JNode pool[512];
    JDOM dom;
    if (jdom_parse_json(&dom, pool, 512, buf, (int)len) == 0) {
        const JNode *o = &dom.nodes[dom.root];
        if (o->type == J_OBJ) {
            const JNode *n = jget(&dom, o, "id");
            if (n) jstr_copy(n, id_out, idcap);
            n = jget(&dom, o, "status");
            if (n) jstr_copy(n, status_out, scap);
            *filled_qty = json_num_str(&dom, o, "filled_qty", 0.0);
            *avg_price = json_num_str(&dom, o, "filled_avg_price", 0.0);
        }
    }
    free(buf);
    (void)limit_fallback; (void)def_price;
}

static void worker_process(Engine *G, const ExecRequest *r) {
    if (!G->options_exec_alpaca) {
        option_exec_result(G, r, 1, r->limit_price, r->qty, NULL, "{\"simulated\":true}", NULL);
        return;
    }
    char hdr[600];
    alpaca_auth_headers(G, hdr, sizeof(hdr));
    char url[384];
    char body[768];
    snprintf(body, sizeof(body),
             "{\"symbol\":\"%s\",\"qty\":\"%.0f\",\"side\":\"%s\",\"type\":\"limit\","
             "\"time_in_force\":\"day\",\"limit_price\":\"%.2f\"}",
             r->symbol, (double)(r->qty < 1 ? 1 : r->qty), r->is_entry ? "buy" : "sell", r->limit_price);
    snprintf(url, sizeof(url), "%s/v2/orders", G->cfg->alpaca_base);
    HttpResponse resp;
    int rc = http_request("POST", url, hdr, body, 12, &resp);
    if (rc != 0 || resp.status < 200 || resp.status >= 300) {
        char err[200];
        snprintf(err, sizeof(err), "submit HTTP %d: %.140s", resp.status,
                 resp.body ? resp.body : (resp.error[0] ? resp.error : "network error"));
        LOGE("option order submit failed: %s", err);
        option_exec_result(G, r, 0, 0, 0, NULL, resp.body ? resp.body : "{}", err);
        http_response_free(&resp);
        return;
    }
    char raw[2048];
    snprintf(raw, sizeof(raw), "%.1800s", resp.body ? resp.body : "{}");
    char oid[80], ostatus[40];
    double fq = 0, favg = 0;
    parse_order_fields(resp.body, oid, sizeof(oid), ostatus, sizeof(ostatus), &fq, &favg, NULL, 0);
    http_response_free(&resp);

    int done = (fq > 0.0 && (strcasecmp(ostatus, "filled") == 0));
    if (!done && strcasecmp(ostatus, "rejected") != 0 && strcasecmp(ostatus, "canceled") != 0 && strcasecmp(ostatus, "expired") != 0 && oid[0]) {
        for (int i = 0; i < 24 && !done; i++) {
            sleep_ms(300);
            char gurl[384];
            snprintf(gurl, sizeof(gurl), "%s/v2/orders/%s", G->cfg->alpaca_base, oid);
            HttpResponse gr;
            if (http_request("GET", gurl, hdr, NULL, 8, &gr) == 0 && gr.status >= 200 && gr.status < 300) {
                snprintf(raw, sizeof(raw), "%.1800s", gr.body ? gr.body : "{}");
                parse_order_fields(gr.body, oid, sizeof(oid), ostatus, sizeof(ostatus), &fq, &favg, NULL, 0);
                if (strcasecmp(ostatus, "filled") == 0) done = 1;
                if (strcasecmp(ostatus, "rejected") == 0 || strcasecmp(ostatus, "canceled") == 0 || strcasecmp(ostatus, "expired") == 0) { http_response_free(&gr); break; }
            }
            http_response_free(&gr);
        }
        if (!done) {
            char durl[384];
            snprintf(durl, sizeof(durl), "%s/v2/orders/%s", G->cfg->alpaca_base, oid);
            HttpResponse dr;
            if (http_request("DELETE", durl, hdr, NULL, 8, &dr) == 0) {
                if (dr.status >= 200 && dr.status < 300) {
                    snprintf(raw, sizeof(raw), "%.1800s", dr.body ? dr.body : raw);
                    char id2[80], st2[40];
                    double fq2 = 0, fav2 = 0;
                    parse_order_fields(dr.body, id2, sizeof(id2), st2, sizeof(st2), &fq2, &fav2, NULL, 0);
                    if (st2[0]) snprintf(ostatus, sizeof(ostatus), "%s", st2);
                    fq = fq2; favg = fav2;
                } else if (dr.body && strstr(dr.body, "already")) {
                    /* may already be filled; poll once more */
                    HttpResponse fr;
                    if (http_request("GET", durl, hdr, NULL, 8, &fr) == 0 && fr.status >= 200 && fr.status < 300) {
                        snprintf(raw, sizeof(raw), "%.1800s", fr.body ? fr.body : "{}");
                        parse_order_fields(fr.body, oid, sizeof(oid), ostatus, sizeof(ostatus), &fq, &favg, NULL, 0);
                    }
                    http_response_free(&fr);
                }
            }
            http_response_free(&dr);
        }
    }
    if (fq > 0.0) {
        if (favg <= 0.0) favg = r->limit_price;
        option_exec_result(G, r, 1, favg, fq, oid, raw, NULL);
    } else {
        char err[200];
        snprintf(err, sizeof(err), "order %s (id=%s) not filled", ostatus[0] ? ostatus : "unknown", oid[0] ? oid : "none");
        option_exec_result(G, r, 0, 0, 0, oid, raw, err);
    }
}

static void *worker_thread_fn(void *arg) {
    Engine *G = (Engine *)arg;
    for (;;) {
        ExecRequest r;
        if (!pop_exec(&r)) {
            if (w_stop) break;
            continue;
        }
        worker_process(G, &r);
    }
    return NULL;
}

static void worker_start(Engine *G) {
    if (w_running) return;
    w_engine = G;
    w_stop = 0;
    w_head = w_tail = w_count = 0;
    if (pthread_create(&w_thread, NULL, worker_thread_fn, G) == 0) w_running = 1;
}

static void worker_stop_and_join(void) {
    if (!w_running) return;
    pthread_mutex_lock(&w_mu);
    w_stop = 1;
    pthread_cond_broadcast(&w_cv);
    pthread_mutex_unlock(&w_mu);
    pthread_join(w_thread, NULL);
    w_running = 0;
}

/* ------------------------------------------------------------------ */
/* Crypto strategy evaluation (locked)                                 */
/* ------------------------------------------------------------------ */

static double crypto_exposure_locked(Engine *G) {
    double exp = 0.0;
    for (int a = 0; a < 3; a++) {
        Position *p = &G->positions[a];
        if (p->status == POS_OPEN) {
            double m = G->assets[a].mark > 0 ? G->assets[a].mark : p->entry_price;
            exp += fabs(m * p->qty);
        }
    }
    return exp;
}

static void crypto_close_locked(Engine *G, int asset, double raw_bid, double raw_ask, double mid,
                                const char *reason, double exit_score, uint64_t now) {
    Position *pos = &G->positions[asset];
    Policy *pol = &G->policies[asset];
    if (pos->status != POS_OPEN) return;
    double slip = G->cfg->crypto_slippage_bps / 10000.0;
    double fill;
    if (pos->side > 0) {
        double b = raw_bid > 0 ? raw_bid : mid;
        fill = b * (1.0 - slip);
    } else {
        double a = raw_ask > 0 ? raw_ask : mid;
        fill = a * (1.0 + slip);
    }
    double qty = pos->qty;
    double gross = (fill - pos->entry_price) * qty * (pos->side > 0 ? 1.0 : -1.0);
    double exit_notional = fill * qty;
    double fee_exit = exit_notional * (G->cfg->crypto_fee_bps / 10000.0);
    double fees = pos->fees_entry + fee_exit;
    double net = gross - fees;
    double entry_notional = pos->entry_price * qty;

    TradeRecord tr;
    memset(&tr, 0, sizeof(tr));
    snprintf(tr.uid, sizeof(tr.uid), "%s", pos->trade_uid);
    tr.asset = asset;
    snprintf(tr.asset_name, sizeof(tr.asset_name), "%s", g_assets[asset]);
    snprintf(tr.venue, sizeof(tr.venue), "%s", g_venues[asset]);
    snprintf(tr.strategy, sizeof(tr.strategy), "%s", pos->strategy);
    snprintf(tr.agent, sizeof(tr.agent), "%s", pos->agent);
    tr.side = pos->side;
    tr.qty = qty;
    tr.entry_price = pos->entry_price;
    tr.exit_price = fill;
    tr.entry_ns = pos->open_ns;
    tr.exit_ns = now;
    tr.hold_ms = pos->open_ns && now > pos->open_ns ? (now - pos->open_ns) / 1000000ULL : 0;
    tr.pnl_gross = gross;
    tr.fees = fees;
    tr.pnl_net = net;
    tr.return_pct = entry_notional > 0 ? net / entry_notional * 100.0 : 0.0;
    tr.entry_score = pos->entry_score;
    tr.exit_score = exit_score;
    snprintf(tr.exit_reason, sizeof(tr.exit_reason), "%s", reason ? reason : "SIGNAL");
    tr.probe = pos->probe;
    tr.entry_notional = entry_notional;
    for (int i = 0; i < COMP_COUNT; i++) tr.entry_comps[i] = pos->entry_comps[i];
    tr.arm = pos->arm;
    tr.regime = pos->regime;
    tr.param_epoch = pos->param_epoch;

    G->crypto_realized += net;
    G->crypto_fees += fees;
    G->crypto_equity = G->crypto_initial + G->crypto_realized;
    record_trade_locked(G, asset, pos, &tr, pol->threshold);
    log_paper_order_locked(G, asset, tr.uid, 0, qty, fill, "FILLED", "{\"venue\":\"in-memory-perp-paper\"}");
    memset(pos, 0, sizeof(*pos));
    pos->status = POS_FLAT;
    (void)pol;
}

static void crypto_open_locked(Engine *G, int asset, const StrategyState *st, double raw_bid,
                               double raw_ask, double mid, double threshold, uint64_t now) {
    Policy *p = &G->policies[asset];
    Position *pos = &G->positions[asset];
    double score = st->last_score;
    int dir = score > 0 ? 1 : -1;
    double slip = G->cfg->crypto_slippage_bps / 10000.0;
    double fill;
    if (dir > 0) {
        double a = raw_ask > 0 ? raw_ask : mid;
        fill = a * (1.0 + slip);
    } else {
        double b = raw_bid > 0 ? raw_bid : mid;
        fill = b * (1.0 - slip);
    }
    if (fill <= 0) return;

    int probe = probe_due(G, p, now);
    double max_exp = G->crypto_equity * G->cfg->risk_crypto_max_exposure * G->risk_multiplier;
    double headroom = max_exp - crypto_exposure_locked(G);
    double target = p->base_notional * arm_scale(p->arm) * G->risk_multiplier * (probe ? 0.25 : 1.0);
    double per_asset_cap = G->crypto_equity * G->cfg->risk_crypto_max_exposure / 2.5;
    if (target > per_asset_cap) target = per_asset_cap;
    if (target > headroom) target = headroom;
    if (target < 100.0) {
        snprintf(G->states[asset].block_reason, sizeof(G->states[asset].block_reason), "crypto exposure cap reached");
        return;
    }
    double qty = target / fill;
    double notional = qty * fill;
    double fee = notional * (G->cfg->crypto_fee_bps / 10000.0);
    double stop_bps = fmax(st->stop_bps, 5.0);
    double tp_bps = fmax(st->tp_bps, 8.0);

    memset(pos, 0, sizeof(*pos));
    pos->status = POS_OPEN;
    pos->side = dir;
    pos->qty = qty;
    pos->qty_filled = qty;
    pos->entry_price = fill;
    pos->mark_price = mid;
    pos->notional = notional;
    pos->fees_entry = fee;
    if (dir > 0) {
        pos->stop_price = fill * (1.0 - stop_bps / 10000.0);
        pos->target_price = fill * (1.0 + tp_bps / 10000.0);
    } else {
        pos->stop_price = fill * (1.0 + stop_bps / 10000.0);
        pos->target_price = fill * (1.0 - tp_bps / 10000.0);
    }
    pos->best_price = fill;
    pos->trail_price = 0.0;
    pos->risk_amount = notional * stop_bps / 10000.0;
    pos->open_ns = now;
    pos->entry_score = score;
    pos->entry_edge_bps = fabs(score) * p->expected_move_bps;
    pos->entry_cost_bps = 2.0 * (G->cfg->crypto_fee_bps + G->cfg->crypto_slippage_bps);
    pos->entry_threshold = threshold;
    for (int i = 0; i < COMP_COUNT; i++) pos->entry_comps[i] = st->comps[i];
    pos->probe = probe;
    pos->arm = p->arm;
    pos->regime = st->regime;
    pos->param_epoch = p->version;
    snprintf(pos->strategy, sizeof(pos->strategy), "%s", p->strategy_name);
    Agent *ag = agent_for_asset(G, asset);
    snprintf(pos->agent, sizeof(pos->agent), "%s", ag ? ag->name : "det");
    gen_uid(pos->trade_uid, sizeof(pos->trade_uid), "trd");
    pos->unrealized = -fee;
    pos->last_mark_ns = now;
    G->orders_sent++;

    char note[160];
    snprintf(note, sizeof(note), "ENTRY %s score=%.3f thr=%.3f edge=%.1fbps%s",
             dir > 0 ? "LONG" : "SHORT", score, threshold, fabs(score) * p->expected_move_bps,
             probe ? " PROBE" : "");
    signal_log_locked(G, asset, dir > 0 ? ACT_LONG : ACT_SHORT, threshold,
                      fabs(score) * p->expected_move_bps, pos->entry_cost_bps, note, 1);
    log_paper_order_locked(G, asset, pos->trade_uid, 1, qty, fill, "FILLED", "{\"venue\":\"in-memory-perp-paper\"}");
    Agent *exec_ag = agent_find(G, "det-EXEC");
    if (exec_ag) { exec_ag->runs++; exec_ag->last_run_ns = now; }
    LOGI("crypto entry %s %s qty=%.6f @ %.4f score=%.3f thr=%.3f%s",
         g_assets[asset], dir > 0 ? "LONG" : "SHORT", qty, fill, score, threshold, probe ? " PROBE" : "");
}

double engine_crypto_trail_stop(int side, double entry, double best, double trail_bps,
                                double rt_cost, int *armed) {
    if (armed) *armed = 0;
    if (entry <= 0.0 || best <= 0.0) return 0.0;
    double best_fav_bps = side > 0 ? (best / entry - 1.0) * 10000.0
                                   : (1.0 - best / entry) * 10000.0;
    double arm_bps = rt_cost + 2.5;
    double lock_bps = rt_cost + 2.0;
    if (best_fav_bps < arm_bps) return 0.0;
    if (armed) *armed = 1;
    if (side > 0)
        return fmax(best * (1.0 - trail_bps / 10000.0), entry * (1.0 + lock_bps / 10000.0));
    return fmin(best * (1.0 + trail_bps / 10000.0), entry * (1.0 - lock_bps / 10000.0));
}

static void eval_crypto_locked(Engine *G, int asset, uint64_t now) {
    AssetInfo *ai = &G->assets[asset];
    StrategyState *st = &G->states[asset];
    Policy *p = &G->policies[asset];
    Position *pos = &G->positions[asset];

    double bid, ask, mid;
    asset_market(ai, &bid, &ask, &mid);
    if (mid <= 0.0) return;
    double spread_bps = (bid > 0.0 && ask >= bid) ? (ask - bid) / ((bid + ask) * 0.5) * 10000.0 : 0.0;
    if (spread_bps > 10.0) spread_bps = 10.0;
    double rt_cost = 2.0 * (G->cfg->crypto_fee_bps + G->cfg->crypto_slippage_bps) + spread_bps;
    strategy_update(asset, st, &(Tick){
        .bid = ai->bid, .ask = ai->ask, .last = ai->last, .mark = ai->mark,
        .bid_qty = ai->bid_qty, .ask_qty = ai->ask_qty, .volume = ai->volume,
        .funding = ai->funding, .ts_ns = ai->last_tick_ns, .has_bid_ask = (ai->bid > 0 && ai->ask > 0)
    }, p, now, rt_cost);

    double eff = strategy_effective_threshold(p, st, now);
    double cost_floor = p->cost_mult * rt_cost / fmax(p->expected_move_bps, 1.0);
    if (eff < cost_floor) eff = cost_floor;
    st->last_threshold = p->threshold;
    st->last_eff_threshold = eff;
    double score = st->last_score;
    G->decisions[asset]++;
    if (score >= eff) st->last_action = ACT_LONG;
    else if (score <= -eff) st->last_action = ACT_SHORT;
    else st->last_action = ACT_HOLD;

    if (pos->status == POS_OPEN) {
        /* mark and exits */
        pos->mark_price = mid;
        pos->last_mark_ns = now;
        double dir = pos->side > 0 ? 1.0 : -1.0;
        double stop_eff = pos->stop_price;
        double trail_bps = fmax(st->trail_bps, 4.0);
        int trailing = 0;
        /* Preserve any previously locked trail stop (ratchet: never loosen after profit). */
        if (pos->side > 0 && pos->trail_price > stop_eff) {
            stop_eff = pos->trail_price;
            trailing = 1;
        } else if (pos->side < 0 && pos->trail_price > 0.0 &&
                   (stop_eff <= 0.0 || pos->trail_price < stop_eff)) {
            stop_eff = pos->trail_price;
            trailing = 1;
        }
        if (pos->side > 0) {
            if (mid > pos->best_price) pos->best_price = mid;
        } else {
            if (mid < pos->best_price || pos->best_price <= 0) pos->best_price = mid;
        }
        /* Cost-aware trailing stop: arm only once the excursion is clearly net-profitable
           after round-trip fees+slippage, and keep the stop at or above a lock price so a
           green position cannot round-trip into a net loss via TRAIL. */
        double entry = pos->entry_price;
        double best = pos->best_price > 0.0 ? pos->best_price : entry;
        int armed = 0;
        double candidate = engine_crypto_trail_stop(pos->side, entry, best, trail_bps, rt_cost, &armed);
        if (armed) {
            /* Ratchet: keep the tightest trail ever reached, even if volatility widens trail_bps. */
            if (pos->trail_price <= 0.0 ||
                (pos->side > 0 && candidate > pos->trail_price) ||
                (pos->side < 0 && candidate < pos->trail_price)) {
                pos->trail_price = candidate;
            } else {
                candidate = pos->trail_price;
            }
            if (pos->side > 0) {
                if (candidate > stop_eff) { stop_eff = candidate; trailing = 1; }
            } else {
                if (stop_eff <= 0.0 || candidate < stop_eff) { stop_eff = candidate; trailing = 1; }
            }
        }
        pos->unrealized = engine_crypto_position_unrealized_locked(G, asset);
        const char *reason = NULL;
        if (pos->side > 0) {
            if (mid <= stop_eff) reason = trailing ? "TRAIL" : "STOP";
            else if (mid >= pos->target_price) reason = "TARGET";
        } else {
            if (mid >= stop_eff) reason = trailing ? "TRAIL" : "STOP";
            else if (mid <= pos->target_price) reason = "TARGET";
        }
        double hold_s = (now - pos->open_ns) / 1e9;
        /* Require a minimum holding period before a signal-reversal exit: short-horizon
           score flips are noisy and exit at near-zero displacement, burning round-trip fees. */
        if (!reason && hold_s >= p->min_hold_s && score * dir <= -fmax(p->exit_threshold, 0.1)) reason = "REVERSAL";
        if (!reason && hold_s >= p->max_hold_s) reason = "TIME";
        if (reason) {
            crypto_close_locked(G, asset, ai->bid, ai->ask, mid, reason, score, now);
        } else {
            snprintf(st->block_reason, sizeof(st->block_reason), "in position (%s) stop=%.4f target=%.4f",
                     pos->side > 0 ? "LONG" : "SHORT", stop_eff, pos->target_price);
            signal_log_locked(G, asset, st->last_action, eff, fabs(score) * p->expected_move_bps, rt_cost,
                              "position open; exit monitoring", 0);
        }
        return;
    }
    if (pos->status != POS_FLAT) return;

    if (G->tune_pending) {
        snprintf(st->block_reason, sizeof(st->block_reason), "queued preset: waiting for positions to flatten");
        return;
    }
    double idle = (double)now / 1e9 - p->last_trade_ns;
    if (idle < p->cooldown_s) {
        snprintf(st->block_reason, sizeof(st->block_reason), "cooldown %.1fs", p->cooldown_s - idle);
        return;
    }
    if (G->halt_new_entries) {
        snprintf(st->block_reason, sizeof(st->block_reason), "risk halt: %.60s", G->halt_reason);
        return;
    }
    if (fabs(score) < eff) {
        snprintf(st->block_reason, sizeof(st->block_reason), "score %.3f below thr %.3f", score, eff);
        signal_log_locked(G, asset, ACT_HOLD, eff, fabs(score) * p->expected_move_bps, rt_cost, "hold", 0);
        return;
    }
    double edge = fabs(score) * p->expected_move_bps;
    if (st->spread_bps > 5.0) {
        snprintf(st->block_reason, sizeof(st->block_reason), "spread %.2fbps too wide", st->spread_bps);
        signal_log_locked(G, asset, ACT_HOLD, eff, edge, rt_cost, "wide spread", 0);
        return;
    }
    if (edge < rt_cost * p->cost_mult) {
        snprintf(st->block_reason, sizeof(st->block_reason), "edge %.1fbps below cost gate %.1fbps", edge, rt_cost * p->cost_mult);
        signal_log_locked(G, asset, ACT_HOLD, eff, edge, rt_cost, "cost gate", 0);
        return;
    }
    /* Trend filter: do not fight an established medium/slow-horizon trend. */
    if ((st->regime == REGIME_TREND_UP && score < 0.0) || (st->regime == REGIME_TREND_DOWN && score > 0.0)) {
        snprintf(st->block_reason, sizeof(st->block_reason), "counter-trend signal (regime %s)", st->regime_name);
        signal_log_locked(G, asset, ACT_HOLD, eff, edge, rt_cost, "regime trend filter", 0);
        return;
    }
    crypto_open_locked(G, asset, st, ai->bid, ai->ask, mid, eff, now);
}

/* ------------------------------------------------------------------ */
/* Options strategy evaluation (locked)                                */
/* ------------------------------------------------------------------ */

static int contract_mark(const OptionContract *c, double *mark) {
    double m = 0.0;
    if (c->bid > 0 && c->ask > 0 && c->ask >= c->bid) m = (c->bid + c->ask) * 0.5;
    else if (c->last > 0) m = c->last;
    else if (c->bid > 0) m = c->bid;
    else if (c->ask > 0) m = c->ask;
    if (m <= 0) return 0;
    *mark = m;
    return 1;
}

static double options_exposure_locked(Engine *G, int exclude_asset) {
    double exp = 0.0;
    for (int a = ASSET_SPY; a <= ASSET_QQQ; a++) {
        if (a == exclude_asset) continue;
        Position *p = &G->positions[a];
        if (p->status == POS_OPEN) {
            const OptionContract *c = &G->options[a][p->option_slot];
            double m = 0.0;
            if (contract_mark(c, &m) && c->symbol[0] && strcmp(c->symbol, p->option_symbol) == 0) exp += m * 100.0 * p->qty;
            else exp += p->notional;
        }
    }
    return exp;
}

/* Computes expected option premium move vs cost. Returns 1 if quote usable. */
static int option_edge_metrics(Engine *G, int asset, const OptionContract *c, double abs_score,
                               double spot, double *edge_bps, double *cost_bps) {
    Policy *p = &G->policies[asset];
    if (!c->valid || c->bid <= 0 || c->ask <= 0 || c->ask < c->bid) return 0;
    double mid = (c->bid + c->ask) * 0.5;
    if (mid <= 0.005) return 0;
    double delta = fabs(c->delta);
    if (delta < 0.02) return 0;
    double gamma = fmax(c->gamma, 0.0);
    double expected_spot_move = abs_score * p->expected_move_bps / 10000.0 * spot;
    double delta_eff = fmin(delta + 0.5 * gamma * expected_spot_move, 1.6);
    double theta_frac = 0.14; /* ~0.14 trading-day worth of theta for longer DTE */
    if (G->cfg->option_target_dte <= 0) {
        /* 0DTE: align theta drag with the configured short max hold instead of
           charging a multi-hour daily theta over a minutes-long trade. */
        theta_frac = p->opt_max_hold_s > 0.0 ? p->opt_max_hold_s / 86400.0 : 0.01;
        if (theta_frac < 0.002) theta_frac = 0.002;
        if (theta_frac > 0.14) theta_frac = 0.14;
    }
    double theta_drag = fabs(c->theta) * theta_frac;
    double exp_opt_move = expected_spot_move * delta_eff + 0.5 * gamma * expected_spot_move * expected_spot_move - theta_drag;
    if (exp_opt_move < 0.0) exp_opt_move = 0.0;
    double exp_edge = exp_opt_move / c->ask * 10000.0;
    double fee_rt_ps = 2.0 * (G->cfg->option_fee_per_contract + G->cfg->option_slippage_per_contract) / 100.0;
    double cost = ((c->ask - c->bid) + fee_rt_ps) / c->ask * 10000.0;
    *edge_bps = exp_edge;
    *cost_bps = cost;
    return 1;
}

static void option_close_position_locked(Engine *G, int asset, const OptionContract *c, uint64_t now) {
    /* Called only in simulated execution mode; Alpaca mode goes through worker. */
    Position *pos = &G->positions[asset];
    if (pos->status != POS_PENDING_EXIT) return;
    double fill = (c && c->bid > 0) ? c->bid : pos->mark_price;
    G->orders_sent++;
    char raw[128];
    snprintf(raw, sizeof(raw), "{\"simulated\":true,\"bid\":%.4f}", c ? c->bid : 0.0);
    option_exit_finalize_locked(G, asset, 1, fill, pos->qty, "sim", raw, NULL);
    (void)now;
}

static void eval_option_locked(Engine *G, int asset, uint64_t now) {
    AssetInfo *ai = &G->assets[asset];
    StrategyState *st = &G->states[asset];
    Policy *p = &G->policies[asset];
    Position *pos = &G->positions[asset];

    double bid, ask, mid;
    asset_market(ai, &bid, &ask, &mid);
    if (mid <= 0.0) return;
    double rt_cost = fmax(1.0, st->spread_bps > 0 ? st->spread_bps : 2.0);
    strategy_update(asset, st, &(Tick){
        .bid = ai->bid, .ask = ai->ask, .last = ai->last, .mark = ai->mark,
        .bid_qty = ai->bid_qty, .ask_qty = ai->ask_qty, .volume = ai->volume,
        .funding = ai->funding, .ts_ns = ai->last_tick_ns, .has_bid_ask = (ai->bid > 0 && ai->ask > 0)
    }, p, now, rt_cost);

    double eff = strategy_effective_threshold(p, st, now);
    st->last_threshold = p->threshold;
    st->last_eff_threshold = eff;
    double score = st->last_score;
    double spot = mid;
    int dir = score >= 0 ? 1 : -1;
    G->decisions[asset]++;
    if (score >= eff) st->last_action = ACT_LONG;
    else if (score <= -eff) st->last_action = ACT_SHORT;
    else st->last_action = ACT_HOLD;

    int slot = dir > 0 ? 0 : 1;
    OptionContract *c_sel = &G->options[asset][slot];
    double sel_edge = 0.0, sel_cost = 0.0;
    int sel_ok = option_edge_metrics(G, asset, c_sel, fabs(score), spot, &sel_edge, &sel_cost);
    st->last_option_spot = spot;
    if (sel_ok) { st->last_option_edge_bps = sel_edge; st->last_option_cost_bps = sel_cost; }

    /* Sync position mark from any matching contract slot */
    if (pos->status == POS_OPEN || pos->status == POS_PENDING_EXIT) {
        OptionContract *pc = &G->options[asset][pos->option_slot];
        if (pc->valid && strcmp(pc->symbol, pos->option_symbol) == 0) {
            double m;
            if (contract_mark(pc, &m)) {
                pos->mark_price = m;
                pos->last_mark_ns = pc->quote_ts_ns ? pc->quote_ts_ns : now;
            }
        }
    }

    if (pos->status == POS_PENDING_ENTRY) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option entry order pending");
        return;
    }
    if (pos->status == POS_PENDING_EXIT) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option exit order pending");
        return;
    }
    if (pos->status == POS_OPEN) {
        double m = pos->mark_price;
        double dirp = pos->side >= 0 ? 1.0 : -1.0;
        double st_m = pos->stop_price, tgt = pos->target_price;
        double trail_pct = p->opt_trail_pct;
        if (pos->trail_price > st_m) st_m = pos->trail_price;
        if (m > pos->best_price) pos->best_price = m;
        double profit_pct = (pos->entry_price > 0) ? (m - pos->entry_price) / pos->entry_price : 0.0;
        double entry_notional = pos->entry_price * 100.0 * pos->qty;
        double fee_rt_frac = entry_notional > 0.0 ? 2.0 * pos->fees_entry / entry_notional : 0.0;
        double protect_frac = fee_rt_frac + 0.02; /* round-trip fees + spread/exit-limit buffer */
        double arm_frac = fmax(0.45 * p->opt_tp_pct, protect_frac + 0.01);
        if (profit_pct >= arm_frac) {
            double trail = fmax(pos->best_price * (1.0 - trail_pct),
                                pos->entry_price * (1.0 + protect_frac));
            if (pos->trail_price > 0.0 && trail < pos->trail_price) trail = pos->trail_price;
            pos->trail_price = trail;
            if (trail > st_m) st_m = trail;
        }
        pos->unrealized = (m - pos->entry_price) * 100.0 * pos->qty * dirp - 2.0 * pos->fees_entry;
        double hold_s = pos->open_ns && now > pos->open_ns ? (now - pos->open_ns) / 1e9 : 0.0;
        const char *reason = NULL;
        if (m <= st_m) reason = (st_m > pos->stop_price + 1e-9) ? "TRAIL" : "STOP";
        else if (m >= tgt) reason = "TAKE_PROFIT";
        else if (score * dirp <= -fmax(p->exit_threshold, 0.1) * 0.85) reason = "SIGNAL_REVERSAL";
        else if (hold_s >= p->opt_max_hold_s) reason = "TIME";
        int req_dte = G->cfg->option_target_dte;
        if (req_dte < 0) req_dte = 0;
        if (req_dte == 0 && !reason && G->next_close_ns && now < G->next_close_ns &&
            (G->next_close_ns - now) <= 10ULL * 60ULL * 1000000000ULL) {
            reason = "EOD_FLATTEN";
        }
        if (!G->market_open) {
            snprintf(st->block_reason, sizeof(st->block_reason), "market closed; holding option position");
            return;
        }
        if (reason) {
            if (now < pos->exit_retry_ns) {
                snprintf(st->block_reason, sizeof(st->block_reason), "exit retry in %.1fs", (pos->exit_retry_ns - now) / 1e9);
                return;
            }
            OptionContract *pc = &G->options[asset][pos->option_slot];
            double exit_limit = pc->bid > 0 ? pc->bid - 0.02 : fmax(0.01, m * 0.9);
            if (exit_limit < 0.01) exit_limit = 0.01;
            pos->exit_reason[0] = '\0';
            snprintf(pos->exit_reason, sizeof(pos->exit_reason), "%s", reason);
            pos->exit_score = score;
            pos->pending_limit = exit_limit;
            pos->pending_since_ns = now;
            if (!G->options_exec_alpaca) {
                pos->status = POS_PENDING_EXIT;
                option_close_position_locked(G, asset, pc, now);
                return;
            }
            pos->status = POS_PENDING_EXIT;
            ExecRequest req;
            memset(&req, 0, sizeof(req));
            req.asset = asset;
            req.is_entry = 0;
            snprintf(req.symbol, sizeof(req.symbol), "%s", pos->option_symbol);
            req.qty = pos->qty;
            req.limit_price = exit_limit;
            req.option_slot = pos->option_slot;
            snprintf(req.trade_uid, sizeof(req.trade_uid), "%s", pos->trade_uid);
            snprintf(req.exit_reason, sizeof(req.exit_reason), "%s", reason);
            enqueue_exec(G, &req);
            snprintf(st->block_reason, sizeof(st->block_reason), "exit order queued: %s", reason);
            return;
        }
        snprintf(st->block_reason, sizeof(st->block_reason), "holding option %s mark=%.2f (%.1f%%)",
                 pos->option_symbol, m, profit_pct * 100.0);
        return;
    }
    if (pos->status != POS_FLAT) return;

    if (G->tune_pending) {
        snprintf(st->block_reason, sizeof(st->block_reason), "queued preset: waiting for positions to flatten");
        return;
    }
    if (!G->market_open) {
        snprintf(st->block_reason, sizeof(st->block_reason), "US options market closed");
        return;
    }
    if (!G->options_account_ok) {
        snprintf(st->block_reason, sizeof(st->block_reason), "Alpaca account not ready");
        return;
    }
    if (G->halt_new_entries) {
        snprintf(st->block_reason, sizeof(st->block_reason), "risk halt: %.60s", G->halt_reason);
        return;
    }
    double idle = (double)now / 1e9 - p->last_trade_ns;
    if (idle < p->cooldown_s) {
        snprintf(st->block_reason, sizeof(st->block_reason), "cooldown %.1fs", p->cooldown_s - idle);
        return;
    }
    if (fabs(score) < eff) {
        snprintf(st->block_reason, sizeof(st->block_reason), "score %.3f below thr %.3f", score, eff);
        signal_log_locked(G, asset, ACT_HOLD, eff, sel_edge, sel_cost, "hold", 0);
        return;
    }
    if (!c_sel->valid || !c_sel->symbol[0]) {
        snprintf(st->block_reason, sizeof(st->block_reason),
                 G->cfg->option_target_dte == 0 ? "waiting for 0DTE chain contract" : "waiting for option chain contract");
        return;
    }
    int req_dte = G->cfg->option_target_dte;
    if (req_dte < 0) req_dte = 0;
    if (c_sel->dte != req_dte) {
        snprintf(st->block_reason, sizeof(st->block_reason), "contract dte=%d does not match required %dDTE",
                 c_sel->dte, req_dte);
        return;
    }
    if (req_dte == 0 && G->next_close_ns && now < G->next_close_ns &&
        (G->next_close_ns - now) <= 15ULL * 60ULL * 1000000000ULL) {
        snprintf(st->block_reason, sizeof(st->block_reason), "0DTE entries paused 15m before close");
        return;
    }
    if (!sel_ok) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option quote unavailable");
        return;
    }
    if (sel_edge < sel_cost * p->cost_mult) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option edge %.0fbps < cost gate %.0fbps",
                 sel_edge, sel_cost * p->cost_mult);
        signal_log_locked(G, asset, ACT_HOLD, eff, sel_edge, sel_cost, "option cost gate", 0);
        return;
    }
    /* stale quote protection (20 min) */
    if (c_sel->quote_ts_ns && now > c_sel->quote_ts_ns && (now - c_sel->quote_ts_ns) > 1200ULL * 1000000000ULL) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option quote stale");
        return;
    }

    int probe = probe_due(G, p, now);
    double premium_budget = G->options_equity * G->cfg->risk_options_max_premium * G->risk_multiplier;
    double headroom = premium_budget - options_exposure_locked(G, asset);
    double ask_c = c_sel->ask;
    double cost_per = ask_c * 100.0;
    int qty = (p->arm == 2 && !probe) ? 2 : 1;
    if (qty > p->max_contracts) qty = p->max_contracts;
    if (qty > G->cfg->risk_max_contracts) qty = G->cfg->risk_max_contracts;
    if (probe) qty = 1;
    while (qty > 0 && qty * cost_per > headroom) qty--;
    if (qty <= 0) {
        snprintf(st->block_reason, sizeof(st->block_reason), "option premium budget reached");
        return;
    }
    double limit = ask_c + 0.02;
    if (limit > ask_c * 1.08) limit = ask_c * 1.08;

    memset(pos, 0, sizeof(*pos));
    pos->status = POS_PENDING_ENTRY;
    pos->side = dir > 0 ? 1 : -1;
    pos->qty = qty;
    pos->qty_filled = 0;
    pos->entry_price = limit;
    pos->mark_price = (c_sel->bid + c_sel->ask) * 0.5;
    pos->notional = limit * 100.0 * qty;
    pos->entry_score = score;
    pos->entry_edge_bps = sel_edge;
    pos->entry_cost_bps = sel_cost;
    pos->entry_threshold = eff;
    for (int i = 0; i < COMP_COUNT; i++) pos->entry_comps[i] = st->comps[i];
    pos->entry_opt_delta = c_sel->delta;
    pos->entry_spot = spot;
    pos->probe = probe;
    pos->arm = p->arm;
    pos->regime = st->regime;
    pos->param_epoch = p->version;
    snprintf(pos->strategy, sizeof(pos->strategy), "%s", p->strategy_name);
    Agent *ag = agent_for_asset(G, asset);
    snprintf(pos->agent, sizeof(pos->agent), "%s", ag ? ag->name : "det");
    gen_uid(pos->trade_uid, sizeof(pos->trade_uid), "trd");
    pos->option_slot = slot;
    snprintf(pos->option_symbol, sizeof(pos->option_symbol), "%s", c_sel->symbol);
    pos->option_type = c_sel->type;
    pos->strike = c_sel->strike;
    snprintf(pos->expiry, sizeof(pos->expiry), "%s", c_sel->expiry);
    pos->pending_limit = limit;
    pos->pending_since_ns = now;

    char note[160];
    snprintf(note, sizeof(note), "%s option %s edge=%.0fbps cost=%.0fbps%s",
             dir > 0 ? "LONG" : "SHORT", c_sel->symbol, sel_edge, sel_cost, probe ? " PROBE" : "");
    signal_log_locked(G, asset, dir > 0 ? ACT_LONG : ACT_SHORT, eff, sel_edge, sel_cost, note, 1);

    if (!G->options_exec_alpaca) {
        char raw[160];
        snprintf(raw, sizeof(raw), "{\"simulated\":true,\"limit\":%.2f}", limit);
        option_entry_finalize_locked(G, asset, 1, limit, (double)qty, "sim", raw, NULL);
        return;
    }
    ExecRequest req;
    memset(&req, 0, sizeof(req));
    req.asset = asset;
    req.is_entry = 1;
    snprintf(req.symbol, sizeof(req.symbol), "%s", pos->option_symbol);
    req.qty = qty;
    req.limit_price = limit;
    req.option_slot = slot;
    snprintf(req.trade_uid, sizeof(req.trade_uid), "%s", pos->trade_uid);
    enqueue_exec(G, &req);
    snprintf(st->block_reason, sizeof(st->block_reason), "entry order queued %s x%d limit=%.2f",
             pos->option_symbol, qty, limit);
    G->orders_sent++;
}

/* ------------------------------------------------------------------ */
/* Public ingestion APIs                                               */
/* ------------------------------------------------------------------ */

void engine_ingest_tick(Engine *G, int asset, const Tick *tick, uint64_t recv_ns, int source) {
    if (asset < 0 || asset >= ASSET_COUNT) return;
    uint64_t proc_start = mono_ns();
    pthread_mutex_lock(&G->mu);
    AssetInfo *ai = &G->assets[asset];
    uint64_t now = tick->ts_ns ? tick->ts_ns : recv_ns;
    /* Use local epoch time for holding/time thresholds so exchange timestamps never distort them. */
    uint64_t local_now = now_ns();
    if (tick->ts_ns && recv_ns > tick->ts_ns) {
        double lat_us = (double)(recv_ns - tick->ts_ns) / 1000.0;
        if (lat_us < 5000000.0) {
            ai->latency_ema_us = ai->latency_ema_us <= 0 ? lat_us : ai->latency_ema_us * 0.9 + lat_us * 0.1;
            if (lat_us > ai->latency_max_us) ai->latency_max_us = lat_us;
        }
    }
    ai->prev_mark = ai->mark;
    if (tick->mark > 0) ai->mark = tick->mark;
    else if (tick->last > 0) ai->mark = tick->last;
    if (tick->last > 0) ai->last = tick->last;
    if (tick->bid > 0) ai->bid = tick->bid;
    if (tick->ask > 0) ai->ask = tick->ask;
    if (tick->bid_qty > 0) ai->bid_qty = tick->bid_qty;
    if (tick->ask_qty > 0) ai->ask_qty = tick->ask_qty;
    if (tick->volume > 0) ai->volume = tick->volume;
    ai->funding = tick->funding;
    ai->last_tick_ns = now;
    ai->last_mark_ns = local_now;
    ai->tick_count++;
    ai->has_market = 1;
    if (ai->mark > 0) {
        if (ai->session_high <= 0 || ai->mark > ai->session_high) ai->session_high = ai->mark;
        if (ai->session_low <= 0 || ai->mark < ai->session_low) ai->session_low = ai->mark;
    }
    G->ticks[asset]++;
    (void)source;
    if (is_crypto_asset(asset)) eval_crypto_locked(G, asset, local_now);
    else eval_option_locked(G, asset, local_now);
    /* Hot-path processing latency (lock wait + in-memory indicators/policy/order decision). */
    {
        double proc_us = (double)(mono_ns() - proc_start) / 1000.0;
        G->latency_ema_us = G->latency_ema_us <= 0 ? proc_us : G->latency_ema_us * 0.9 + proc_us * 0.1;
        if (proc_us > G->latency_max_us) G->latency_max_us = proc_us;
    }
    pthread_mutex_unlock(&G->mu);
}

void engine_ingest_option_quote(Engine *G, const char *symbol, double bid, double ask,
                                double last, double delta, double gamma, double theta,
                                double iv, uint64_t qts_ns, int source) {
    if (!symbol || !*symbol) return;
    pthread_mutex_lock(&G->mu);
    uint64_t now = qts_ns ? qts_ns : now_ns();
    for (int a = ASSET_SPY; a <= ASSET_QQQ; a++) {
        for (int s = 0; s < OPTION_SLOTS; s++) {
            OptionContract *c = &G->options[a][s];
            if (!c->valid || strcmp(c->symbol, symbol) != 0) continue;
            if (bid > 0) c->bid = bid;
            if (ask > 0) c->ask = ask;
            if (last > 0) c->last = last;
            if (delta != 0.0) c->delta = delta;
            if (gamma != 0.0) c->gamma = gamma;
            if (theta != 0.0) c->theta = theta;
            if (iv > 0) c->iv = iv;
            double m;
            if (contract_mark(c, &m)) {
                c->mid = m;
                if (c->ask > 0) c->spread_pct = (c->ask - c->bid) / c->mid * 100.0;
            }
            c->quote_ts_ns = now;
            c->quote_source = source;
            c->quote_count++;
        }
    }
    pthread_mutex_unlock(&G->mu);
}

void engine_update_market_clock(Engine *G, int is_open, uint64_t next_open_ns,
                                uint64_t next_close_ns, const char *status) {
    pthread_mutex_lock(&G->mu);
    int was_open = G->market_open;
    G->market_open = is_open ? 1 : 0;
    G->next_open_ns = next_open_ns;
    G->next_close_ns = next_close_ns;
    if (status) snprintf(G->market_status, sizeof(G->market_status), "%s", status);
    G->last_clock_ns = now_ns();
    G->clock_valid = 1;
    if (was_open != G->market_open) {
        alert_add_locked(G, "info", "alpaca-clock", G->market_open ? "US equity/options market OPEN" : "US equity/options market CLOSED",
                         "%s", G->market_status);
    }
    pthread_mutex_unlock(&G->mu);
}

void engine_update_account(Engine *G, double equity, double buying_power,
                           double options_bp, const char *status, int ok) {
    pthread_mutex_lock(&G->mu);
    G->options_account_ok = ok ? 1 : 0;
    if (equity > 0) G->options_broker_equity = equity;
    if (buying_power > 0) G->options_buying_power = buying_power;
    if (options_bp > 0) G->options_options_bp = options_bp;
    if (status) snprintf(G->options_account_status, sizeof(G->options_account_status), "%s", status);
    G->last_account_sync_ns = now_ns();
    pthread_mutex_unlock(&G->mu);
}

void engine_set_option_contract(Engine *G, int asset, int slot, const OptionContract *c) {
    if (asset < ASSET_SPY || asset > ASSET_QQQ || slot < 0 || slot >= OPTION_SLOTS) return;
    pthread_mutex_lock(&G->mu);
    OptionContract *dst = &G->options[asset][slot];
    int changed = (!dst->valid || strcmp(dst->symbol, c->symbol) != 0);
    if (changed) {
        *dst = *c;
        G->options_chain_version++;
        if (G->option_sub_version < 1000000) G->option_sub_version++;
        if (c->valid && c->symbol[0]) {
            char ct[8];
            snprintf(ct, sizeof(ct), "%s", g_assets[asset]);
            LOGI("option chain %s slot %d -> %s %s strike %.1f exp %s bid %.2f ask %.2f delta %.3f",
                 ct, slot, c->symbol, c->type == 'C' ? "CALL" : "PUT", c->strike, c->expiry, c->bid, c->ask, c->delta);
        }
    } else {
        /* preserve live ws quote if it is newer than REST snapshot */
        double bid = dst->bid, ask = dst->ask, last = dst->last, mark = dst->mid;
        uint64_t qts = dst->quote_ts_ns;
        int qsrc = dst->quote_source;
        int qcnt = dst->quote_count;
        double delta = dst->delta, gamma = dst->gamma, theta = dst->theta, iv = dst->iv;
        *dst = *c;
        if (qts > c->quote_ts_ns) {
            dst->bid = bid; dst->ask = ask; dst->last = last; dst->mid = mark; dst->quote_ts_ns = qts;
            dst->quote_source = qsrc; dst->quote_count = qcnt;
            dst->delta = delta; dst->gamma = gamma; dst->theta = theta; dst->iv = iv;
        }
    }
    db_save_contract(asset, dst);
    pthread_mutex_unlock(&G->mu);
}

void engine_clear_option_contracts(Engine *G, int asset) {
    if (asset < ASSET_SPY || asset > ASSET_QQQ) return;
    pthread_mutex_lock(&G->mu);
    for (int s = 0; s < OPTION_SLOTS; s++) memset(&G->options[asset][s], 0, sizeof(OptionContract));
    G->options_chain_version++;
    pthread_mutex_unlock(&G->mu);
}

int engine_option_symbols(Engine *G, char symbols[][40], int max_symbols) {
    int n = 0;
    pthread_mutex_lock(&G->mu);
    for (int a = ASSET_SPY; a <= ASSET_QQQ; a++) {
        for (int s = 0; s < OPTION_SLOTS && n < max_symbols; s++) {
            OptionContract *c = &G->options[a][s];
            if (c->valid && c->symbol[0]) {
                int dup = 0;
                for (int k = 0; k < n; k++) if (strcmp(symbols[k], c->symbol) == 0) { dup = 1; break; }
                if (!dup) snprintf(symbols[n++], 40, "%s", c->symbol);
            }
        }
    }
    pthread_mutex_unlock(&G->mu);
    return n;
}

/* ------------------------------------------------------------------ */
/* Feeds registration                                                  */
/* ------------------------------------------------------------------ */

int engine_register_feed(Engine *G, const char *name, const char *url) {
    pthread_mutex_lock(&G->mu);
    int idx = G->n_feeds < FEEDS_MAX ? G->n_feeds++ : FEEDS_MAX - 1;
    FeedStatus *f = &G->feeds[idx];
    memset(f, 0, sizeof(*f));
    snprintf(f->name, sizeof(f->name), "%s", name ? name : "feed");
    snprintf(f->url, sizeof(f->url), "%s", url ? url : "");
    pthread_mutex_unlock(&G->mu);
    return idx;
}

void engine_feed_set_connected(Engine *G, int idx, int connected, const char *subs) {
    if (idx < 0 || idx >= FEEDS_MAX) return;
    pthread_mutex_lock(&G->mu);
    FeedStatus *f = &G->feeds[idx];
    if (connected) {
        if (!f->connected && f->ever_connected) f->reconnects++;
        f->connected = 1;
        f->ever_connected = 1;
        f->last_connect_ns = now_ns();
        f->last_error[0] = '\0';
        if (subs) snprintf(f->subscriptions, sizeof(f->subscriptions), "%s", subs);
    } else {
        f->connected = 0;
    }
    pthread_mutex_unlock(&G->mu);
}

void engine_feed_set_error(Engine *G, int idx, const char *err, int is_reconnect) {
    if (idx < 0 || idx >= FEEDS_MAX) return;
    pthread_mutex_lock(&G->mu);
    FeedStatus *f = &G->feeds[idx];
    f->connected = 0;
    if (err) snprintf(f->last_error, sizeof(f->last_error), "%s", err);
    if (is_reconnect) f->reconnects++;
    LOGW("feed %s: %s", f->name, err ? err : "error");
    pthread_mutex_unlock(&G->mu);
}

void engine_feed_note_msg(Engine *G, int idx) {
    if (idx < 0 || idx >= FEEDS_MAX) return;
    pthread_mutex_lock(&G->mu);
    G->feeds[idx].last_msg_ns = now_ns();
    G->feeds[idx].msg_count++;
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* Unrealized P&L, risk, AI guardrails                                 */
/* ------------------------------------------------------------------ */

double engine_crypto_position_unrealized_locked(Engine *G, int asset) {
    if (asset < 0 || asset >= 3) return 0.0;
    Position *p = &G->positions[asset];
    if (p->status != POS_OPEN && p->status != POS_PENDING_EXIT) return 0.0;
    AssetInfo *ai = &G->assets[asset];
    double bid = ai->bid, ask = ai->ask, mid = 0.0;
    if (bid > 0 && ask > 0 && ask >= bid) mid = (bid + ask) * 0.5;
    else if (ai->last > 0) mid = ai->last;
    else if (ai->mark > 0) mid = ai->mark;
    else mid = p->entry_price;
    double slip = G->cfg->crypto_slippage_bps / 10000.0;
    double exit_est = p->side > 0 ? (bid > 0 ? bid : mid) * (1.0 - slip)
                                   : (ask > 0 ? ask : mid) * (1.0 + slip);
    double gross = (exit_est - p->entry_price) * p->qty * (p->side > 0 ? 1.0 : -1.0);
    double fee_exit = exit_est * p->qty * (G->cfg->crypto_fee_bps / 10000.0);
    return gross - p->fees_entry - fee_exit;
}

double engine_crypto_unrealized_locked(Engine *G) {
    double u = 0.0;
    for (int a = 0; a < 3; a++) u += engine_crypto_position_unrealized_locked(G, a);
    return u;
}

double engine_options_unrealized_locked(Engine *G) {
    double u = 0.0;
    for (int a = ASSET_SPY; a <= ASSET_QQQ; a++) {
        Position *p = &G->positions[a];
        if (p->status == POS_OPEN || p->status == POS_PENDING_EXIT) {
            double m = p->mark_price > 0 ? p->mark_price : p->entry_price;
            double fees_rt = 2.0 * (p->fees_entry > 0 ? p->fees_entry : 0.0);
            u += (m - p->entry_price) * 100.0 * p->qty - fees_rt;
        }
    }
    return u;
}

double engine_crypto_equity_locked(Engine *G) {
    return G->crypto_initial + G->crypto_realized + engine_crypto_unrealized_locked(G);
}

void engine_refresh_unrealized_locked(Engine *G) {
    G->options_unrealized = engine_options_unrealized_locked(G);
    G->options_equity = G->options_initial + G->options_realized + G->options_unrealized;
    double cu = engine_crypto_unrealized_locked(G);
    G->crypto_equity = G->crypto_initial + G->crypto_realized + cu;
    if (G->crypto_equity > G->crypto_peak) G->crypto_peak = G->crypto_equity;
    if (G->options_equity > G->options_peak) G->options_peak = G->options_equity;
}

static void risk_update_locked(Engine *G, uint64_t now) {
    char today[16];
    utc_day(today, sizeof(today), now);
    if (strcmp(today, G->crypto_day) != 0) {
        memset(G->crypto_day, 0, sizeof(G->crypto_day));
        snprintf(G->crypto_day, sizeof(G->crypto_day), "%s", today);
        G->crypto_day_start = G->crypto_equity;
    }
    if (strcmp(today, G->options_day)) {
        memset(G->options_day, 0, sizeof(G->options_day));
        snprintf(G->options_day, sizeof(G->options_day), "%s", today);
        G->options_day_start = G->options_equity;
    }
    engine_refresh_unrealized_locked(G);

    double crypto_dd = G->crypto_peak > 0 ? (G->crypto_peak - G->crypto_equity) / G->crypto_peak : 0.0;
    double options_dd = G->options_peak > 0 ? (G->options_peak - G->options_equity) / G->options_peak : 0.0;
    double crypto_day = G->crypto_day_start > 0 ? (G->crypto_day_start - G->crypto_equity) / G->crypto_day_start : 0.0;
    double options_day = G->options_day_start > 0 ? (G->options_day_start - G->options_equity) / G->options_day_start : 0.0;
    int halt = 0;
    char reason[160];
    reason[0] = '\0';
    double lim = G->cfg->risk_daily_loss_limit;
    double ddlim = G->cfg->risk_max_drawdown;
    if (crypto_day > lim) { halt = 1; snprintf(reason, sizeof(reason), "crypto daily loss %.2f%% > %.2f%%", crypto_day * 100, lim * 100); }
    else if (options_day > lim) { halt = 1; snprintf(reason, sizeof(reason), "options daily loss %.2f%% > %.2f%%", options_day * 100, lim * 100); }
    else if (crypto_dd > ddlim) { halt = 1; snprintf(reason, sizeof(reason), "crypto drawdown %.2f%% > %.2f%%", crypto_dd * 100, ddlim * 100); }
    else if (options_dd > ddlim) { halt = 1; snprintf(reason, sizeof(reason), "options drawdown %.2f%% > %.2f%%", options_dd * 100, ddlim * 100); }
    if (halt && !G->halt_new_entries) {
        G->halt_new_entries = 1;
        G->halt_until_ns = now + 1800000000000ULL;
        snprintf(G->halt_reason, sizeof(G->halt_reason), "%s", reason);
        alert_add_locked(G, "error", "det-RISK", "Risk circuit breaker tripped", "%s - new entries halted for 30m", reason);
    } else if (!halt && G->halt_new_entries) {
        if (G->halt_reason[0] == '\0' || now >= G->halt_until_ns || strstr(G->halt_reason, "daily") || strstr(G->halt_reason, "drawdown")) {
            G->halt_new_entries = 0;
            G->halt_reason[0] = '\0';
            alert_add_locked(G, "info", "det-RISK", "Risk halt cleared", "Loss/drawdown back within configured limits");
        }
    }
}

int engine_apply_threshold_delta_locked(Engine *G, int asset, double delta, const char *note) {
    if (asset < 0 || asset >= ASSET_COUNT) return 0;
    Policy *p = &G->policies[asset];
    double old = p->threshold;
    double max_step = 0.04;
    if (delta > max_step) delta = max_step;
    if (delta < -max_step) delta = -max_step;
    double nt = clampd(old + delta, fmax(p->threshold_min, 0.05), p->threshold_max);
    if (fabs(nt - old) < 1e-9) return 0;
    p->threshold = nt;
    p->version++;
    p->ai_influenced = 1;
    p->last_update_ns = (double)now_ns() / 1e9;
    snprintf(p->last_ai_note, sizeof(p->last_ai_note), "%s", note ? note : "AI threshold adjustment");
    db_save_policy(asset, p);
    char msg[256];
    snprintf(msg, sizeof(msg), "%s threshold %.3f -> %.3f (%+.3f) %s", g_assets[asset], old, nt, nt - old, note ? note : "");
    alert_add_locked(G, "info", "ai-DEEPSEEK-STRATEGIST", "AI adjusted strategy threshold", "%s", msg);
    Agent *ai = agent_ai_strategist(G);
    if (ai) { ai->applied++; snprintf(ai->last_ai_action, sizeof(ai->last_ai_action), "%s", msg); }
    return 1;
}

int engine_apply_weight_deltas_locked(Engine *G, int asset, const double deltas[COMP_COUNT], const char *note) {
    if (asset < 0 || asset >= ASSET_COUNT) return 0;
    Policy *p = &G->policies[asset];
    int changed = 0;
    for (int i = 0; i < COMP_COUNT; i++) {
        double d = clampd(deltas[i], -0.25, 0.25);
        double nw = clampd(p->w[i] + d, 0.0, 2.5);
        if (fabs(nw - p->w[i]) > 1e-9) changed = 1;
        p->w[i] = nw;
    }
    if (!changed) return 0;
    p->version++;
    p->ai_influenced = 1;
    p->last_update_ns = (double)now_ns() / 1e9;
    snprintf(p->last_ai_note, sizeof(p->last_ai_note), "%s", note ? note : "AI weight adjustment");
    db_save_policy(asset, p);
    char msg[256];
    snprintf(msg, sizeof(msg), "%s strategy weights adjusted (w=[%.2f,%.2f,%.2f,%.2f,%.2f,%.2f]) %s",
             g_assets[asset], p->w[0], p->w[1], p->w[2], p->w[3], p->w[4], p->w[5], note ? note : "");
    alert_add_locked(G, "info", "ai-DEEPSEEK-STRATEGIST", "AI adjusted strategy weights", "%s", msg);
    Agent *ai = agent_ai_strategist(G);
    if (ai) { ai->applied++; snprintf(ai->last_ai_action, sizeof(ai->last_ai_action), "%s", msg); }
    return 1;
}

void engine_apply_risk_multiplier_locked(Engine *G, double target, const char *note) {
    double old = G->risk_multiplier;
    target = clampd(target, 0.40, 1.50);
    if (fabs(target - old) < 0.005) return;
    G->risk_multiplier = target;
    char msg[192];
    snprintf(msg, sizeof(msg), "Risk multiplier %.2f -> %.2f (%s)", old, target, note ? note : "AI risk review");
    alert_add_locked(G, "info", "ai-DEEPSEEK-RISK", "AI adjusted risk multiplier", "%s", msg);
    Agent *ai = agent_ai_risk(G);
    if (ai) {
        ai->applied++;
        snprintf(ai->last_ai_action, sizeof(ai->last_ai_action), "%s", msg);
    }
}

void engine_ai_log_reflection(Engine *G, const Reflection *r, const char *trigger,
                              const char *prompt_summary, const char *response_json, const char *error) {
    pthread_mutex_lock(&G->mu);
    Reflection *slot = &G->reflections[G->refl_head];
    *slot = *r;
    slot->seq = ++G->refl_seq;
    snprintf(slot->trigger, sizeof(slot->trigger), "%s", trigger ? trigger : "scheduled");
    G->refl_head = (G->refl_head + 1) % REFLECTIONS_MAX;
    if (G->refl_count < REFLECTIONS_MAX) G->refl_count++;
    db_save_reflection(slot, trigger, prompt_summary, response_json, error);
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* Auto-tune / validation controller                                   */
/* ------------------------------------------------------------------ */

static void tune_policy_preset(int asset, Policy *p) {
    strategy_policy_default(asset, p);
    if (asset == ASSET_BTC) {
        p->cost_mult = 2.00; p->expected_move_bps = 35.0; p->exit_threshold = 0.80;
        p->max_hold_s = 600.0; p->cooldown_s = 150.0; p->probe_after_s = 900.0; p->min_hold_s = 180.0;
    } else if (asset == ASSET_ETH) {
        p->cost_mult = 2.00; p->expected_move_bps = 40.0; p->exit_threshold = 0.80;
        p->max_hold_s = 540.0; p->cooldown_s = 150.0; p->probe_after_s = 900.0; p->min_hold_s = 160.0;
    } else if (asset == ASSET_SOL) {
        p->cost_mult = 2.20; p->expected_move_bps = 50.0; p->exit_threshold = 0.80;
        p->max_hold_s = 420.0; p->cooldown_s = 180.0; p->probe_after_s = 900.0; p->min_hold_s = 140.0;
    } else {
        p->cost_mult = 1.50;
    }
}

static int tune_positions_flat(const Engine *G) {
    for (int a = 0; a < ASSET_COUNT; a++) {
        if (G->positions[a].status != POS_FLAT) return 0;
    }
    return 1;
}

static void tune_save_state(Engine *G, const char *event) {
    char meta[384];
    snprintf(meta, sizeof(meta),
             "{\"active\":%s,\"pending\":%s,\"passed\":%s,\"adjustments\":%d,\"started_ns\":%llu,\"event\":\"%s\"}",
             G->tune_active ? "true" : "false", G->tune_pending ? "true" : "false",
             G->tune_passed ? "true" : "false",
             G->tune_adjustments, (unsigned long long)G->tune_started_ns, event ? event : "");
    db_save_system_state("auto_tune", meta);
}

void engine_tune_metrics_locked(Engine *G, TuneMetrics *out) {
    memset(out, 0, sizeof(*out));
    if (G->tune_started_ns == 0) return;
    for (int i = 0; i < TRADES_MAX; i++) {
        TradeRecord *t = &G->trades[i];
        if (!t->seq || t->exit_ns < G->tune_started_ns) continue;
        if (t->asset < 0 || t->asset >= 3) continue;
        double notional = t->entry_notional > 1.0 ? t->entry_notional : 1.0;
        double gb = t->pnl_gross / notional * 10000.0;
        double fb = t->fees / notional * 10000.0;
        double nb = t->pnl_net / notional * 10000.0;
        out->trades++;
        out->net += t->pnl_net;
        out->gross_bps += gb;
        out->fee_bps += fb;
        out->net_bps += nb;
        if (t->pnl_net > 0.0) { out->wins++; out->win_sum += t->pnl_net; }
        else out->loss_sum += t->pnl_net;
        int a = t->asset;
        out->asset_trades[a]++;
        out->asset_net[a] += t->pnl_net;
        out->asset_net_bps[a] += nb;
        out->asset_gross_bps[a] += gb;
        out->asset_fee_bps[a] += fb;
        if (t->pnl_net > 0.0) out->asset_wins[a]++;
    }
    if (out->trades > 0) {
        double dn = (double)out->trades;
        out->gross_bps /= dn; out->fee_bps /= dn; out->net_bps /= dn;
    }
    for (int a = 0; a < 3; a++) {
        if (out->asset_trades[a] > 0) {
            double dn = (double)out->asset_trades[a];
            out->asset_net_bps[a] /= dn;
            out->asset_gross_bps[a] /= dn;
            out->asset_fee_bps[a] /= dn;
        }
    }
}

int engine_tune_apply_locked(Engine *G) {
    if (!tune_positions_flat(G)) {
        if (!G->tune_pending) {
            G->tune_pending = 1;
            alert_add_locked(G, "info", "auto-tune", "Preset queued; draining positions",
                             "New entries are paused. Existing positions will continue normal exit management; the preset and baseline will start when all positions are flat.");
            tune_save_state(G, "queued_until_flat");
        }
        return 1;
    }
    db_backup_policies();
    uint64_t now = now_ns();
    double now_s = (double)now / 1e9;
    G->tune_pending = 0;
    for (int a = 0; a < ASSET_COUNT; a++) {
        tune_policy_preset(a, &G->policies[a]);
        G->policies[a].last_trade_ns = now_s;
        G->policies[a].last_update_ns = now_s;
        G->policies[a].ai_influenced = 0;
        snprintf(G->policies[a].last_ai_note, sizeof(G->policies[a].last_ai_note), "auto-tune conservative preset");
        strategy_state_init(&G->states[a]);
        db_save_policy(a, &G->policies[a]);
    }
    agents_init(G);
    G->risk_multiplier = 0.50;
    G->tune_active = 1;
    G->tune_passed = 0;
    G->tune_adjustments = 0;
    G->tune_started_ns = now;
    G->tune_last_eval_seq = G->trade_seq;
    G->ai_enabled = 0;
    G->cfg->ai_enabled = 0;
    G->cfg->ai_reflect_interval_sec = 1800;
    G->cfg->ai_risk_interval_sec = 900;
    alert_add_locked(G, "info", "auto-tune", "Conservative preset applied",
                     "Policies reset to validation defaults; risk multiplier 0.50; AI frozen; baseline started. Spread included in crypto cost gate; probe size 0.25x.");
    tune_save_state(G, "preset_applied");
    return 0;
}

void engine_tune_stop_locked(Engine *G) {
    if (!G->tune_active && !G->tune_pending && G->tune_started_ns == 0) return;
    int was_pending = G->tune_pending;
    G->tune_pending = 0;
    G->tune_active = 0;
    alert_add_locked(G, "info", "auto-tune",
                     was_pending ? "Queued baseline cancelled" : "Auto-tune monitoring stopped",
                     was_pending ? "The preset was not applied and new entries are permitted again."
                                 : "Policies and AI state unchanged; baseline metrics remain visible.");
    tune_save_state(G, was_pending ? "queue_cancelled" : "stopped");
}

void engine_tune_set_ai_locked(Engine *G, int enabled) {
    G->ai_enabled = enabled ? 1 : 0;
    G->cfg->ai_enabled = G->ai_enabled;
    if (enabled) {
        G->cfg->ai_reflect_interval_sec = 1800;
        G->cfg->ai_risk_interval_sec = 900;
    }
    alert_add_locked(G, "info", "auto-tune", enabled ? "AI auto-tuning resumed" : "AI auto-tuning frozen",
                     enabled ? "Strategist interval 1800s; Risk Critic interval 900s." : "Scheduled AI reflections paused at runtime.");
    tune_save_state(G, enabled ? "ai_resumed" : "ai_frozen");
}

static void engine_tune_auto_locked(Engine *G, uint64_t now) {
    if (!G->tune_active || G->tune_passed) return;
    TuneMetrics m;
    engine_tune_metrics_locked(G, &m);
    if (m.trades < 20) return;
    if (G->trade_seq - G->tune_last_eval_seq < 15) return;
    double pf = m.loss_sum < 0.0 ? m.win_sum / (-m.loss_sum) : (m.win_sum > 0.0 ? 99.0 : 0.0);
    int pass = m.net_bps > 0.0 && m.gross_bps > m.fee_bps + 2.0 && pf > 1.2;
    if (pass) {
        G->tune_passed = 1;
        char msg[256];
        snprintf(msg, sizeof(msg), "%d crypto trades: net %.2f bps/trade, gross %.2f vs fees %.2f bps, PF %.2f. Gate passed; keep size conservative and continue sampling.",
                 m.trades, m.net_bps, m.gross_bps, m.fee_bps, pf);
        alert_add_locked(G, "success", "auto-tune", "Validation gate passed", "%s", msg);
        tune_save_state(G, "gate_passed");
        return;
    }
    if (G->tune_adjustments >= 5) {
        G->tune_active = 0;
        alert_add_locked(G, "warning", "auto-tune", "Auto-tune needs manual intervention",
                         "Five bounded tightening steps did not produce positive net expectancy (%d trades, net %.2f bps/trade). Improve signal/horizon or disable an asset manually.",
                         m.trades, m.net_bps);
        tune_save_state(G, "manual_intervention");
        return;
    }
    int changed = 0;
    char detail[320]; size_t off = 0;
    for (int a = 0; a < 3; a++) {
        if (m.asset_trades[a] < 5 || m.asset_net_bps[a] >= 0.0) continue;
        Policy *p = &G->policies[a];
        double old_cm = p->cost_mult;
        if (p->cost_mult < 3.5) p->cost_mult = fmin(3.5, p->cost_mult + 0.20);
        if (p->cooldown_s < 600.0) p->cooldown_s = fmin(600.0, p->cooldown_s + 30.0);
        if (p->min_hold_s < 300.0) p->min_hold_s = fmin(300.0, p->min_hold_s + 15.0);
        p->version++;
        snprintf(p->last_ai_note, sizeof(p->last_ai_note), "auto-tune tighten: baseline negative");
        db_save_policy(a, p);
        changed = 1;
        if (off + 96 < sizeof(detail))
            off += (size_t)snprintf(detail + off, sizeof(detail) - off, "%s%s cost_mult %.2f->%.2f",
                                    off ? "; " : "", g_assets[a], old_cm, p->cost_mult);
    }
    if (changed) {
        G->tune_adjustments++;
        G->tune_started_ns = now;
        G->tune_last_eval_seq = G->trade_seq;
        alert_add_locked(G, "warning", "auto-tune", "Auto-tune tightened risk",
                         "Baseline gate failed (%d trades, net %.2f bps/trade, gross %.2f vs fees %.2f bps). Bounded step %d/5: %s. Baseline restarted.",
                         m.trades, m.net_bps, m.gross_bps, m.fee_bps, G->tune_adjustments, detail);
        tune_save_state(G, "tightened");
    } else {
        G->tune_last_eval_seq = G->trade_seq;
    }
}

/* ------------------------------------------------------------------ */
/* Periodic maintenance                                                */
/* ------------------------------------------------------------------ */

void engine_periodic(Engine *G) {
    uint64_t now = now_ns();
    pthread_mutex_lock(&G->mu);
    risk_update_locked(G, now);
    if (now - G->last_equity_sample_ns >= 5000000000ULL) {
        G->last_equity_sample_ns = now;
        EquityPoint *e = &G->equity[G->eq_head];
        e->ts_ns = now;
        e->crypto_equity = G->crypto_equity;
        e->options_equity = G->options_equity;
        e->total_equity = G->crypto_equity + G->options_equity;
        e->crypto_realized = G->crypto_realized;
        e->options_realized = G->options_realized;
        e->fees = G->crypto_fees + G->options_fees;
        double exp = crypto_exposure_locked(G) + options_exposure_locked(G, -1);
        e->exposure = exp;
        G->eq_head = (G->eq_head + 1) % EQUITY_HIST_MAX;
        if (G->eq_count < EQUITY_HIST_MAX) G->eq_count++;
        char meta[256];
        snprintf(meta, sizeof(meta), "{\"risk_multiplier\":%.3f,\"market_open\":%s,\"halt\":%s}",
                 G->risk_multiplier, G->market_open ? "true" : "false", G->halt_new_entries ? "true" : "false");
        db_save_equity(e, G->crypto_realized, G->options_realized,
                       engine_crypto_unrealized_locked(G), G->options_unrealized,
                       G->crypto_fees + G->options_fees, exp, meta);
    }
    if (now - G->last_market_sample_ns >= 20000000000ULL) {
        G->last_market_sample_ns = now;
        for (int a = 0; a < ASSET_COUNT; a++) {
            if (G->assets[a].has_market) db_save_market_sample(a, &G->assets[a], &G->states[a]);
        }
    }
    if (now - G->last_perf_save_ns >= 30000000000ULL) {
        G->last_perf_save_ns = now;
        for (int a = 0; a < G->n_agents; a++) db_save_agent_perf(&G->agents[a]);
        for (int a = 0; a < ASSET_COUNT; a++) db_save_policy(a, &G->policies[a]);
        char meta[512];
        snprintf(meta, sizeof(meta),
                 "{\"crypto_equity\":%.4f,\"options_equity\":%.4f,\"total_equity\":%.4f,"
                 "\"crypto_realized\":%.4f,\"options_realized\":%.4f,\"risk_multiplier\":%.4f,"
                 "\"market_open\":%s,\"halt\":%s}",
                 G->crypto_equity, G->options_equity, G->crypto_equity + G->options_equity,
                 G->crypto_realized, G->options_realized, G->risk_multiplier,
                 G->market_open ? "true" : "false", G->halt_new_entries ? "true" : "false");
        db_save_system_state("engine_summary", meta);
    }
    if (G->tune_pending && tune_positions_flat(G)) {
        engine_tune_apply_locked(G);
    }
    engine_tune_auto_locked(G, now);
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void engine_init(Engine *G, Config *cfg) {
    memset(G, 0, sizeof(*G));
    pthread_mutex_init(&G->mu, NULL);
    G->cfg = cfg;
    G->started_ns = now_ns();
    G->risk_multiplier = 1.0;
    G->crypto_initial = cfg->crypto_initial_equity;
    G->options_initial = cfg->options_initial_equity;
    G->crypto_equity = G->crypto_initial;
    G->options_equity = G->options_initial;
    G->crypto_peak = G->crypto_initial;
    G->options_peak = G->options_initial;
    G->crypto_day_start = G->crypto_initial;
    G->options_day_start = G->options_initial;
    utc_day(G->crypto_day, sizeof(G->crypto_day), G->started_ns);
    utc_day(G->options_day, sizeof(G->options_day), G->started_ns);
    G->options_exec_alpaca = (strcasecmp(cfg->options_execution, "alpaca") == 0 && cfg->alpaca_key[0] && cfg->alpaca_secret[0]) ? 1 : 0;
    snprintf(G->options_exec_note, sizeof(G->options_exec_note), "%s",
             G->options_exec_alpaca ? "Alpaca paper options execution" : "Simulated options fills (no Alpaca exec)");
    G->ai_enabled = cfg->ai_enabled;
    snprintf(G->ai_status, sizeof(G->ai_status), "idle");
    snprintf(G->ai_model, sizeof(G->ai_model), "%s", cfg->llm_model);
    snprintf(G->ai_cli, sizeof(G->ai_cli), "%s", cfg->llm_cli);
    snprintf(G->market_status, sizeof(G->market_status), "clock not synced");
    snprintf(G->halt_reason, sizeof(G->halt_reason), "");

    for (int a = 0; a < ASSET_COUNT; a++) {
        AssetInfo *ai = &G->assets[a];
        snprintf(ai->name, sizeof(ai->name), "%s", g_assets[a]);
        snprintf(ai->venue, sizeof(ai->venue), "%s", g_venues[a]);
        ai->is_option = a >= ASSET_SPY ? 1 : 0;
        if (a == ASSET_BTC) snprintf(ai->stream_symbol, sizeof(ai->stream_symbol), "%s", cfg->kraken_sym_btc);
        else if (a == ASSET_ETH) snprintf(ai->stream_symbol, sizeof(ai->stream_symbol), "%s", cfg->kraken_sym_eth);
        else if (a == ASSET_SOL) snprintf(ai->stream_symbol, sizeof(ai->stream_symbol), "%s", cfg->kraken_sym_sol);
        else snprintf(ai->stream_symbol, sizeof(ai->stream_symbol), "%s", g_assets[a]);
        snprintf(ai->indicator_name, sizeof(ai->indicator_name), "%s", g_indicators[a]);
        snprintf(ai->indicator_short, sizeof(ai->indicator_short), "%s", g_ind_short[a]);
        strategy_state_init(&G->states[a]);
        strategy_policy_default(a, &G->policies[a]);
        G->positions[a].status = POS_FLAT;
        G->positions[a].option_slot = 0;
        for (int s = 0; s < OPTION_SLOTS; s++) memset(&G->options[a][s], 0, sizeof(OptionContract));
    }
    strcpy(G->assets[ASSET_BTC].indicator_desc, "3-horizon microprice cascade + flow + breakout + funding carry");
    strcpy(G->assets[ASSET_ETH].indicator_desc, "volatility compression -> flow expansion oscillator");
    strcpy(G->assets[ASSET_SOL].indicator_desc, "velocity shock ladder + trade-intensity burst");
    strcpy(G->assets[ASSET_SPY].indicator_desc, "slow drift + VWAP pin + order-flow confirmation via near-ATM options");
    strcpy(G->assets[ASSET_QQQ].indicator_desc, "thrust / breakout convexity via near-ATM options");

    agents_init(G);

    int loaded_k = 0;
    db_bootstrap(cfg, G->policies, G->knowledge, &loaded_k, KNOWLEDGE_MAX);
    if (loaded_k <= 0) {
        agents_seed_knowledge(G);
    } else {
        G->n_knowledge = loaded_k;
    }

    engine_register_feed(G, "kraken-derivatives", cfg->kraken_ws);
    engine_register_feed(G, "alpaca-iex-stocks", cfg->alpaca_data_ws);
    engine_register_feed(G, "alpaca-options-msgpack", cfg->alpaca_options_ws);
    engine_register_feed(G, "alpaca-rest", cfg->alpaca_base);

    for (int a = 0; a < ASSET_COUNT; a++) {
        double now_s = (double)G->started_ns / 1e9;
        G->policies[a].last_update_ns = now_s;
        /* Make sure probes can begin promptly on a fresh process without waiting a full probe window. */
        if (G->policies[a].last_trade_ns <= 0.0) G->policies[a].last_trade_ns = now_s - 0.35 * G->policies[a].probe_after_s;
    }

    worker_start(G);
    G->initialized = 1;
}

void engine_start(Engine *G) {
    pthread_mutex_lock(&G->mu);
    G->started_ns = now_ns();
    snprintf(G->ai_status, sizeof(G->ai_status), "%s", G->ai_enabled ? "idle (awaiting schedule)" : "disabled");
    alert_add_locked(G, "info", "engine", "KESTREL started",
                     "Crypto: Kraken derivatives paper ledger (live data). Options: %s. Risk multiplier %.2f. AI: %s (%s).",
                     G->options_exec_note, G->risk_multiplier, G->ai_enabled ? "enabled" : "disabled", G->ai_model);
    pthread_mutex_unlock(&G->mu);
}

void engine_shutdown(Engine *G) {
    if (!G->initialized) return;
    pthread_mutex_lock(&G->mu);
    G->shutting_down = 1;
    pthread_mutex_unlock(&G->mu);
    worker_stop_and_join();
}
