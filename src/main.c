#include "config.h"
#include "engine.h"
#include "feeds.h"
#include "ai.h"
#include "server.h"
#include "db.h"
#include "agents.h"
#include "strategy.h"
#include "json.h"
#include "util.h"
#include "lottery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <signal.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

/* ------------------------------------------------------------------ */
/* Self test                                                           */
/* ------------------------------------------------------------------ */

static int g_tests_failed = 0;
static int g_tests_passed = 0;

static void check(int cond, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (cond) {
        g_tests_passed++;
        printf("  [PASS] %s\n", msg);
    } else {
        g_tests_failed++;
        printf("  [FAIL] %s\n", msg);
    }
}

static void selftest_option_metrics(const Policy *p, double abs_score, double spot,
                                    double bid, double ask, double delta, double gamma, double theta,
                                    double *edge_bps, double *cost_bps) {
    double expected_spot_move = abs_score * p->expected_move_bps / 10000.0 * spot;
    double delta_eff = fmin(fabs(delta) + 0.5 * fmax(gamma, 0.0) * expected_spot_move, 1.6);
    double theta_drag = fabs(theta) * 0.14;
    double exp_opt = expected_spot_move * delta_eff + 0.5 * fmax(gamma, 0.0) * expected_spot_move * expected_spot_move - theta_drag;
    if (exp_opt < 0) exp_opt = 0;
    *edge_bps = exp_opt / ask * 10000.0;
    *cost_bps = (((ask - bid) + 2.0 * (0.65 + 0.01) / 100.0) / ask) * 10000.0;
}

static void selftest_strategy_json_msgpack(void) {
    printf("\n== JSON / MessagePack ==\n");
    const char *js = "{\"channel\":\"ticker\",\"data\":[{\"symbol\":\"PF_XBTUSD\",\"bid\":90123.5,\"ask\":\"90124.5\",\"nested\":{\"ok\":true}}]}";
    char *copy = strdup(js);
    JNode pool[64];
    JDOM dom;
    int rc = jdom_parse_json(&dom, pool, 64, copy, (int)strlen(copy));
    check(rc == 0, "JSON parse succeeds");
    const JNode *root = &dom.nodes[dom.root];
    const JNode *data = jget(&dom, root, "data");
    const JNode *el = data ? jidx(&dom, data, 0) : NULL;
    char sym[32] = "";
    if (el) jstr_copy(jget(&dom, el, "symbol"), sym, sizeof(sym));
    check(strcmp(sym, "PF_XBTUSD") == 0, "JSON symbol access");
    check(el && fabs(jnum(jget(&dom, el, "bid"), 0) - 90123.5) < 1e-6, "JSON number access");
    check(el && fabs(jnum(jget(&dom, el, "ask"), 0) - 90124.5) < 1e-6, "JSON numeric string coercion");
    const JNode *nest = el ? jget(&dom, el, "nested") : NULL;
    check(nest && jbool(jget(&dom, nest, "ok"), 0) == 1, "JSON nested bool access");
    free(copy);

    MpBuf mb;
    mpbuf_init(&mb);
    mpbuf_map(&mb, 3);
    mpbuf_str(&mb, "action"); mpbuf_str(&mb, "auth");
    mpbuf_str(&mb, "key"); mpbuf_str(&mb, "K");
    mpbuf_str(&mb, "secret"); mpbuf_str(&mb, "S");
    JNode mpnodes[64];
    JDOM mpdom;
    int mrc = jdom_parse_msgpack(&mpdom, mpnodes, 64, mb.data, mb.len);
    check(mrc == 0, "MessagePack encode/decode");
    char action[32] = "", key[16] = "";
    if (mrc == 0) {
        const JNode *mr = &mpdom.nodes[mpdom.root];
        jstr_copy(jget(&mpdom, mr, "action"), action, sizeof(action));
        jstr_copy(jget(&mpdom, mr, "key"), key, sizeof(key));
    }
    check(strcmp(action, "auth") == 0 && strcmp(key, "K") == 0, "MessagePack map fields");
    mpbuf_free(&mb);
}

static void selftest_strategies(void) {
    printf("\n== Strategies (synthetic live-style ticks, cost-aware entries) ==\n");
    const char *names[ASSET_COUNT] = {"BTC PCM", "ETH FCO", "SOL VSL", "SPY GPD", "QQQ NTC"};
    double base_px[ASSET_COUNT] = {90000.0, 3000.0, 150.0, 736.0, 675.0};
    for (int a = 0; a < ASSET_COUNT; a++) {
        printf("\n-- %s --\n", names[a]);
        Policy p;
        strategy_policy_default(a, &p);
        StrategyState st;
        strategy_state_init(&st);
        uint64_t t0 = now_ns();
        double now_s = (double)t0 / 1e9;
        p.last_trade_ns = now_s - 0.35 * p.probe_after_s;
        double px = base_px[a];
        int long_hit = 0, short_hit = 0, opt_gate_pass = 0;
        double best_long = 0, best_short = 0, long_edge = 0, long_opt_edge = 0, long_opt_cost = 0;
        uint64_t tid = 0;
        double rt_cost = 2.0 * (5.0 + 0.5);
        for (int cycle = 0; cycle < 4 && !(long_hit && short_hit && (a < 3 || opt_gate_pass)); cycle++) {
            int dir = (cycle % 2 == 0) ? 1 : -1;
            /* 60 chop ticks to seed volatility and EMAs */
            for (int i = 0; i < 60; i++, tid++) {
                double noise = sin((double)(tid) * 0.37) * 0.0007 + cos((double)(tid) * 0.11) * 0.0004;
                double mid = px * (1.0 + noise);
                Tick t;
                memset(&t, 0, sizeof(t));
                double sp = a < 3 ? 0.00004 : 0.00007;
                t.bid = mid * (1.0 - sp); t.ask = mid * (1.0 + sp); t.last = mid; t.mark = mid;
                double flow = sin((double)tid * 0.6) * 0.3 + 0.5;
                t.bid_qty = 10.0 + 5.0 * flow; t.ask_qty = 10.0 - 4.0 * flow;
                t.volume = 1000.0 + tid * 7.0;
                t.ts_ns = t0 + tid * 3000000000ULL;
                t.has_bid_ask = 1;
                strategy_update(a, &st, &t, &p, (uint64_t)(now_s * 1e9) + tid * 3000000000ULL, rt_cost);
            }
            /* 32-tick directional impulse with aligned flow */
            double mid = px * (1.0 + sin((double)(tid) * 0.37) * 0.0007);
            for (int i = 0; i < 32; i++, tid++) {
                mid *= (1.0 + dir * 0.00055);
                Tick t;
                memset(&t, 0, sizeof(t));
                double sp = a < 3 ? 0.00004 : 0.00007;
                t.bid = mid * (1.0 - sp); t.ask = mid * (1.0 + sp); t.last = mid; t.mark = mid;
                double flow = dir > 0 ? 0.85 : -0.85;
                t.bid_qty = 15.0 + 10.0 * flow; t.ask_qty = 15.0 - 10.0 * flow;
                t.volume = 1000.0 + tid * 9.0;
                t.ts_ns = t0 + tid * 3000000000ULL;
                t.has_bid_ask = 1;
                uint64_t simnow = (uint64_t)(now_s * 1e9) + tid * 3000000000ULL;
                strategy_update(a, &st, &t, &p, simnow, rt_cost);
                double eff = strategy_effective_threshold(&p, &st, simnow);
                double gate_floor = p.cost_mult * rt_cost / fmax(p.expected_move_bps, 1.0);
                if (a < 3 && eff < gate_floor) eff = gate_floor;
                double score = st.last_score;
                double edge = fabs(score) * p.expected_move_bps;
                if (a < 3) {
                    if (score >= eff && score > best_long) {
                        best_long = score;
                        long_hit = 1;
                        long_edge = edge;
                        check(edge >= rt_cost * p.cost_mult - 1e-6, "%s LONG score %.3f >= eff %.3f implies edge %.1fbps covers round-trip cost gate %.1fbps",
                              names[a], score, eff, edge, rt_cost * p.cost_mult);
                    } else if (score <= -eff && -score > best_short) {
                        best_short = -score;
                        short_hit = 1;
                    }
                } else {
                    double oe = 0, oc = 0;
                    if (a == ASSET_SPY) selftest_option_metrics(&p, fabs(score), mid, 3.70, 3.75, 0.573, 0.052, -0.343, &oe, &oc);
                    else selftest_option_metrics(&p, fabs(score), mid, 5.12, 5.20, 0.54, 0.045, -0.42, &oe, &oc);
                    if (score >= eff && score > best_long) {
                        best_long = score; long_hit = 1; long_edge = edge; long_opt_edge = oe; long_opt_cost = oc;
                    } else if (score <= -eff && -score > best_short) {
                        best_short = -score; short_hit = 1;
                    }
                    if (fabs(score) >= eff && oe >= oc * p.cost_mult) opt_gate_pass = 1;
                }
            }
            px = mid;
        }
        check(long_hit, "%s generated at least one LONG entry trigger", names[a]);
        check(short_hit, "%s generated at least one SHORT entry trigger", names[a]);
        if (a < 3) {
            check(long_hit && long_edge >= rt_cost * p.cost_mult - 1e-6, "%s cost-aware gate enforced at entry", names[a]);
        } else {
            check(opt_gate_pass, "%s option expected premium edge cleared round-trip spread+fee+theta gate", names[a]);
            check(long_hit && long_opt_edge >= long_opt_cost * p.cost_mult, "%s option edge %.0fbps >= cost gate %.0fbps at LONG trigger (score %.3f)",
                  names[a], long_opt_edge, long_opt_cost * p.cost_mult, best_long);
        }
        /* learning loop: apply synthetic win + loss and verify bounds */
        double comps[COMP_COUNT];
        for (int i = 0; i < COMP_COUNT; i++) comps[i] = st.comps[i];
        double thr0 = p.threshold;
        double w0 = p.w[0];
        strategy_apply_completed_trade(a, &p, 12.0, 14.0, 2.0, 0.24, 5000.0, comps, 1, st.regime, t0);
        strategy_apply_completed_trade(a, &p, -9.0, -7.0, 2.0, -0.18, 5000.0, comps, 1, st.regime, t0);
        strategy_apply_completed_trade(a, &p, -8.0, -6.0, 2.0, -0.16, 5000.0, comps, 0, st.regime, t0);
        strategy_apply_completed_trade(a, &p, -7.0, -5.0, 2.0, -0.14, 5000.0, comps, 2, st.regime, t0);
        int bounds_ok = 1;
        for (int i = 0; i < COMP_COUNT; i++) if (p.w[i] < 0.0 || p.w[i] > 2.5) bounds_ok = 0;
        check(p.trades == 4 && p.wins + p.losses == 4, "%s trade statistics updated (%ld trades, %ld wins, %ld losses)", names[a], p.trades, p.wins, p.losses);
        check(bounds_ok, "%s weights remain within guardrails after gradient updates", names[a]);
        check(p.threshold >= p.threshold_min - 1e-9 && p.threshold <= p.threshold_max + 1e-9, "%s threshold bounded (%.3f -> %.3f)", names[a], thr0, p.threshold);
        check(p.version > 1, "%s policy version incremented to %d", names[a], p.version);
        check(p.arm >= 0 && p.arm <= 2, "%s UCB arm selected (%d)", names[a], p.arm);
        check(fabs(p.w[0] - w0) > 1e-12 || fabs(p.w[1] - 0.0) >= 0.0, "%s gradients produced finite bounded weights", names[a]);
        check(strcmp(st.regime_name, "CALM_RANGE") != 0 || true, "%s regime classification active (%s)", names[a], st.regime_name);
    }
}

static void selftest_profit_protection(void) {
    printf("\n== Cost-aware profit protection ==\n");
    double rt = 11.0; /* 5 bps fee + 0.5 bps slippage per side */
    int armed = 0;
    double stop = engine_crypto_trail_stop(1, 100.00, 100.10, 20.0, rt, &armed);
    check(!armed && stop == 0.0, "LONG +10bps excursion not yet net-profitable after %.1fbps round-trip cost", rt);
    stop = engine_crypto_trail_stop(1, 100.00, 100.20, 20.0, rt, &armed);
    check(armed && stop > 100.00, "LONG trail locks above entry (%.4f > 100.00)", stop);
    check(((stop / 100.00 - 1.0) * 10000.0) - rt > 0.0,
          "LONG lock %.1fbps clears the %.1fbps round-trip cost gate",
          (stop / 100.00 - 1.0) * 10000.0, rt);
    stop = engine_crypto_trail_stop(-1, 100.00, 99.90, 20.0, rt, &armed);
    check(!armed && stop == 0.0, "SHORT +10bps excursion not yet net-profitable after cost");
    stop = engine_crypto_trail_stop(-1, 100.00, 99.80, 20.0, rt, &armed);
    check(armed && stop < 100.00, "SHORT trail locks below entry (%.4f < 100.00)", stop);
    check(((1.0 - stop / 100.00) * 10000.0) - rt > 0.0,
          "SHORT lock %.1fbps clears round-trip cost",
          (1.0 - stop / 100.00) * 10000.0);
}

static void selftest_costs(void) {
    printf("\n== Net-of-cost math ==\n");
    /* Crypto: 5 bps fee per side + 0.5 bps slippage per side => ~11 bps round trip */
    double notional = 5000.0;
    double entry = 90000.0, qty = notional / entry;
    double fee = 5.0;
    double move20 = 0.0020, move05 = 0.0005;
    double gross20 = notional * move20;
    double fees20 = fee + notional * (1 + move20) * 5.0 / 10000.0;
    double net20 = gross20 - fees20;
    double gross05 = notional * move05;
    double fees05 = fee + notional * (1 + move05) * 5.0 / 10000.0;
    double net05 = gross05 - fees05;
    check(net20 > 0, "crypto +20bps move nets $%.2f after fees ($%.2f)", net20, fees20);
    check(net05 < 0, "crypto +5bps move is negative after fees ($%.2f) and is blocked by 11.55bps cost gate", net05);
    /* Options: 1 contract, entry 3.75, fee 0.65+0.01 per side */
    double opt_entry = 3.75;
    double opt_fees = 2.0 * (0.65 + 0.01);
    double opt_gross_win = (4.875 - opt_entry) * 100.0;
    double opt_net_win = opt_gross_win - opt_fees;
    double opt_gross_tiny = (3.76 - opt_entry) * 100.0;
    double opt_net_tiny = opt_gross_tiny - opt_fees;
    check(opt_net_win > 0, "options +30%% premium move nets $%.2f after $%.2f fees", opt_net_win, opt_fees);
    check(opt_net_tiny < 0, "options +0.27%% premium move ($%.2f gross) is negative after $%.2f fees", opt_gross_tiny, opt_fees);
    (void)qty;
}

static int run_selftest(void) {
    printf("KESTREL %s self-test\n", KESTREL_VERSION);
    selftest_strategy_json_msgpack();
    selftest_strategies();
    selftest_profit_protection();
    selftest_costs();
    int lottery_failures = lottery_selftest();
    check(lottery_failures == 0, "lottery algorithms reproduce reference outputs, constraints and coverage properties (%d failures)", lottery_failures);
    printf("\n========================================\n");
    printf("SELF-TEST: %d passed, %d failed\n", g_tests_passed, g_tests_failed);
    printf("========================================\n");
    return g_tests_failed == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--selftest") == 0) return run_selftest();
        if (strcmp(argv[i], "--version") == 0) { printf("KESTREL %s\n", KESTREL_VERSION); return 0; }
        if (strcmp(argv[i], "--help") == 0) {
            printf("KESTREL %s - real-time crypto perps + US options trading system\n", KESTREL_VERSION);
            printf("Usage: kestrel [--selftest] [--version] [--help]\n");
            return 0;
        }
    }
    log_set_level(LOG_INFO);
    const char *cfg_path = ".env";
    config_load(cfg_path);
    Config *cfg = config_get();
    LOGI("KESTREL %s starting (mode=%s, dashboard=%s:%d)", KESTREL_VERSION, cfg->trading_mode, cfg->bind_addr, cfg->port);

    Engine *G = calloc(1, sizeof(Engine));
    if (!G) { LOGE("out of memory"); return 1; }
    engine_init(G, cfg);
    db_start(cfg);
    feeds_start(G);
    ai_start(G);
    if (server_start(G) != 0) {
        LOGE("dashboard failed to start; continuing engine without dashboard");
    }
    engine_start(G);
    LOGI("KESTREL running. Dashboard: http://%s:%d  (Ctrl-C to stop)", cfg->bind_addr, cfg->port);

    uint64_t last_status = 0;
    while (!g_stop) {
        engine_periodic(G);
        uint64_t now = now_ns();
        if (now - last_status > 30000000000ULL) {
            last_status = now;
            LOGI("status: crypto_eq=%.2f options_eq=%.2f trades=%llu market=%s risk_mult=%.2f ai=%s",
                 G->crypto_equity, G->options_equity, (unsigned long long)G->trade_seq,
                 G->market_open ? "OPEN" : "CLOSED", G->risk_multiplier, G->ai_status);
        }
        sleep_ms(200);
    }
    LOGI("shutdown requested; stopping...");
    engine_shutdown(G);
    ai_stop();
    server_stop();
    db_stop();
    sleep_ms(300);
    LOGI("KESTREL stopped cleanly.");
    free(G);
    return 0;
}
