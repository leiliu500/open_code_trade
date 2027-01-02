#include "feeds.h"
#include "engine.h"
#include "ws.h"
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

/* feed indices match registration order in engine_init */
#define F_KRAKEN 0
#define F_STOCKS 1
#define F_OPTIONS 2
#define F_REST 3

static const char *g_assets[ASSET_COUNT] = {"BTC", "ETH", "SOL", "SPY", "QQQ"};

/* ------------------------------------------------------------------ */
/* JSON helpers                                                        */
/* ------------------------------------------------------------------ */

#define PJ_NODE_CAP 16384

typedef struct {
    char *buf;
    JNode *nodes;
    JDOM dom;
    int ok;
} ParsedJson;

static int pj_parse(ParsedJson *p, const char *text, size_t len) {
    memset(p, 0, sizeof(*p));
    if (!text || len == 0) return -1;
    p->buf = malloc(len + 1);
    p->nodes = malloc(sizeof(JNode) * PJ_NODE_CAP);
    if (!p->buf || !p->nodes) { free(p->buf); free(p->nodes); p->buf = NULL; p->nodes = NULL; return -1; }
    memcpy(p->buf, text, len);
    p->buf[len] = '\0';
    p->ok = (jdom_parse_json(&p->dom, p->nodes, PJ_NODE_CAP, p->buf, (int)len) == 0);
    return p->ok ? 0 : -1;
}

static void pj_free(ParsedJson *p) {
    free(p->buf);
    free(p->nodes);
    p->buf = NULL;
    p->nodes = NULL;
    p->ok = 0;
}

static double jget_num(const JDOM *d, const JNode *o, const char *key, double def) {
    const JNode *n = jget(d, o, key);
    if (!n) return def;
    if (n->type == J_NUM) return n->num;
    if (n->type == J_STR) return atof(n->str ? n->str : "");
    return def;
}

static void jget_str(const JDOM *d, const JNode *o, const char *key, char *out, size_t cap, const char *def) {
    const JNode *n = jget(d, o, key);
    if (n && n->type == J_STR) jstr_copy(n, out, cap);
    else snprintf(out, cap, "%s", def ? def : "");
}

static uint64_t ts_from_field(const JDOM *d, const JNode *o, const char *key) {
    char buf[64];
    const JNode *n = jget(d, o, key);
    if (!n || n->type != J_STR) return 0;
    jstr_copy(n, buf, sizeof(buf));
    return parse_iso8601(buf);
}

/* ------------------------------------------------------------------ */
/* Kraken derivatives feed                                             */
/* ------------------------------------------------------------------ */

typedef struct KrakenMap {
    const char *sym;
    int asset;
} KrakenMap;

static void kraken_handle_text(Engine *G, const char *text, size_t len) {
    ParsedJson pj;
    if (pj_parse(&pj, text, len) != 0) return;
    const JNode *root = &pj.dom.nodes[pj.dom.root];
    if (root->type != J_OBJ) { pj_free(&pj); return; }
    char channel[32], type[24];
    jget_str(&pj.dom, root, "channel", channel, sizeof(channel), "");
    jget_str(&pj.dom, root, "type", type, sizeof(type), "");
    const JNode *data = jget(&pj.dom, root, "data");
    if (strcmp(channel, "ticker") == 0 && data && data->type == J_ARR) {
        int n = jlen(data);
        for (int i = 0; i < n; i++) {
            const JNode *o = jidx(&pj.dom, data, i);
            if (!o || o->type != J_OBJ) continue;
            char sym[40];
            jget_str(&pj.dom, o, "symbol", sym, sizeof(sym), "");
            int asset = -1;
            if (strcmp(sym, G->cfg->kraken_sym_btc) == 0) asset = ASSET_BTC;
            else if (strcmp(sym, G->cfg->kraken_sym_eth) == 0) asset = ASSET_ETH;
            else if (strcmp(sym, G->cfg->kraken_sym_sol) == 0) asset = ASSET_SOL;
            if (asset < 0) continue;
            Tick t;
            memset(&t, 0, sizeof(t));
            t.bid = jget_num(&pj.dom, o, "bid", 0);
            t.ask = jget_num(&pj.dom, o, "ask", 0);
            t.last = jget_num(&pj.dom, o, "last", 0);
            t.mark = jget_num(&pj.dom, o, "mark", 0);
            t.bid_qty = jget_num(&pj.dom, o, "bid_qty", 0);
            t.ask_qty = jget_num(&pj.dom, o, "ask_qty", 0);
            t.volume = jget_num(&pj.dom, o, "volume", 0);
            t.funding = jget_num(&pj.dom, o, "funding_rate", 0);
            t.ts_ns = ts_from_field(&pj.dom, o, "timestamp");
            if (!t.ts_ns) t.ts_ns = now_ns();
            t.has_bid_ask = (t.bid > 0 && t.ask > 0);
            engine_ingest_tick(G, asset, &t, now_ns(), 0);
        }
        engine_feed_note_msg(G, F_KRAKEN);
    } else if (strcmp(channel, "heartbeat") == 0 || strcmp(channel, "status") == 0) {
        engine_feed_note_msg(G, F_KRAKEN);
    } else if (root) {
        /* subscribe ack */
        engine_feed_note_msg(G, F_KRAKEN);
    }
    pj_free(&pj);
}

static void *kraken_thread(void *arg) {
    Engine *G = (Engine *)arg;
    int backoff_ms = 1000;
    for (;;) {
        if (G->shutting_down) break;
        WsClient ws;
        if (ws_connect(&ws, G->cfg->kraken_ws, 12000) != 0) {
            char err[200];
            snprintf(err, sizeof(err), "connect: %s", ws.err);
            engine_feed_set_error(G, F_KRAKEN, err, 1);
            sleep_ms(backoff_ms);
            if (backoff_ms < 10000) backoff_ms *= 2;
            continue;
        }
        char sub[512];
        snprintf(sub, sizeof(sub),
                 "{\"method\":\"subscribe\",\"params\":{\"channel\":\"ticker\",\"symbol\":[\"%s\",\"%s\",\"%s\"],\"asset_class\":\"derivatives\"}}",
                 G->cfg->kraken_sym_btc, G->cfg->kraken_sym_eth, G->cfg->kraken_sym_sol);
        if (ws_send_text(&ws, sub, strlen(sub)) != 0) {
            engine_feed_set_error(G, F_KRAKEN, "subscribe send failed", 1);
            ws_close(&ws);
            sleep_ms(2000);
            continue;
        }
        engine_feed_set_connected(G, F_KRAKEN, 1, "ticker: PF_XBTUSD, PF_ETHUSD, PF_SOLUSD (derivatives)");
        backoff_ms = 1000;
        uint64_t last_ping = mono_ns();
        uint64_t last_msg = mono_ns();
        while (!G->shutting_down) {
            unsigned char *msg = NULL;
            size_t mlen = 0;
            int op = 0;
            int r = ws_recv_message(&ws, &msg, &mlen, &op, 1000);
            if (r < 0) {
                engine_feed_set_error(G, F_KRAKEN, ws.err[0] ? ws.err : "connection lost", 1);
                break;
            }
            if (r == 0) {
                uint64_t nowm = mono_ns();
                if (nowm - last_ping > 15000000000ULL) {
                    ws_ping(&ws);
                    last_ping = nowm;
                }
                if (nowm - last_msg > 45000000000ULL) {
                    /* no data for a while (quiet market); ping to keep NAT/TLS alive */
                    ws_ping(&ws);
                    last_msg = nowm;
                }
                continue;
            }
            last_msg = mono_ns();
            if (op == 1 && msg) kraken_handle_text(G, (const char *)msg, mlen);
            else engine_feed_note_msg(G, F_KRAKEN);
            free(msg);
        }
        ws_close(&ws);
        if (!G->shutting_down) sleep_ms(1500);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Alpaca IEX stock feed (JSON)                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    double bid, ask, bid_qty, ask_qty, last, cum_volume;
    int has_bid_ask;
} StockLocal;

static void stocks_handle_json(Engine *G, StockLocal st[2], const char *text, size_t len, int *auth_ok) {
    ParsedJson pj;
    if (pj_parse(&pj, text, len) != 0) return;
    const JNode *root = &pj.dom.nodes[pj.dom.root];
    if (root->type != J_ARR) { pj_free(&pj); return; }
    int n = jlen(root);
    for (int i = 0; i < n; i++) {
        const JNode *o = jidx(&pj.dom, root, i);
        if (!o || o->type != J_OBJ) continue;
        char T[8];
        jget_str(&pj.dom, o, "T", T, sizeof(T), "");
        if (strcmp(T, "success") == 0) {
            char m[64];
            jget_str(&pj.dom, o, "msg", m, sizeof(m), "");
            if (strstr(m, "authenticated")) *auth_ok = 1;
        } else if (strcmp(T, "error") == 0) {
            char m[160];
            jget_str(&pj.dom, o, "msg", m, sizeof(m), "error");
            LOGW("alpaca stock ws error: %s", m);
            engine_feed_set_connected(G, F_STOCKS, 0, NULL);
            snprintf(G->feeds[F_STOCKS].last_error, sizeof(G->feeds[F_STOCKS].last_error), "ws: %.160s", m);
        } else if (strcmp(T, "q") == 0 || strcmp(T, "t") == 0) {
            char S[16];
            jget_str(&pj.dom, o, "S", S, sizeof(S), "");
            int idx = strcmp(S, "SPY") == 0 ? 0 : (strcmp(S, "QQQ") == 0 ? 1 : -1);
            if (idx < 0) continue;
            int asset = ASSET_SPY + idx;
            StockLocal *ls = &st[idx];
            uint64_t ts = ts_from_field(&pj.dom, o, "t");
            if (!ts) ts = now_ns();
            if (strcmp(T, "q") == 0) {
                double bp = jget_num(&pj.dom, o, "bp", 0), ap = jget_num(&pj.dom, o, "ap", 0);
                if (bp > 0) ls->bid = bp;
                if (ap > 0) ls->ask = ap;
                double bs = jget_num(&pj.dom, o, "bs", 0), as = jget_num(&pj.dom, o, "as", 0);
                if (bs > 0) ls->bid_qty = bs;
                if (as > 0) ls->ask_qty = as;
                if (ls->bid > 0 && ls->ask > 0) ls->has_bid_ask = 1;
                double mid = ls->has_bid_ask ? (ls->bid + ls->ask) * 0.5 : 0;
                Tick t;
                memset(&t, 0, sizeof(t));
                t.bid = ls->bid; t.ask = ls->ask; t.bid_qty = ls->bid_qty; t.ask_qty = ls->ask_qty;
                t.last = ls->last; t.mark = mid > 0 ? mid : ls->last;
                t.volume = ls->cum_volume;
                t.ts_ns = ts; t.has_bid_ask = ls->has_bid_ask;
                engine_ingest_tick(G, asset, &t, now_ns(), 0);
            } else {
                double p = jget_num(&pj.dom, o, "p", 0), s = jget_num(&pj.dom, o, "s", 0);
                if (p <= 0) continue;
                ls->last = p;
                if (s > 0) ls->cum_volume += s;
                Tick t;
                memset(&t, 0, sizeof(t));
                t.bid = ls->bid; t.ask = ls->ask; t.bid_qty = ls->bid_qty; t.ask_qty = ls->ask_qty;
                t.last = p;
                t.mark = ls->has_bid_ask ? (ls->bid + ls->ask) * 0.5 : p;
                t.volume = ls->has_bid_ask ? ls->cum_volume : p; /* feed strategy a monotonically useful volume proxy */
                if (!ls->has_bid_ask) t.volume = ls->cum_volume;
                t.ts_ns = ts; t.has_bid_ask = ls->has_bid_ask;
                engine_ingest_tick(G, asset, &t, now_ns(), 0);
            }
            engine_feed_note_msg(G, F_STOCKS);
        }
    }
    pj_free(&pj);
}

static void *stocks_thread(void *arg) {
    Engine *G = (Engine *)arg;
    int backoff_ms = 1000;
    for (;;) {
        if (G->shutting_down) break;
        WsClient ws;
        if (ws_connect(&ws, G->cfg->alpaca_data_ws, 12000) != 0) {
            char err[200];
            snprintf(err, sizeof(err), "connect: %s", ws.err);
            engine_feed_set_error(G, F_STOCKS, err, 1);
            sleep_ms(backoff_ms);
            if (backoff_ms < 10000) backoff_ms *= 2;
            continue;
        }
        char auth[512];
        snprintf(auth, sizeof(auth), "{\"action\":\"auth\",\"key\":\"%s\",\"secret\":\"%s\"}",
                 G->cfg->alpaca_key, G->cfg->alpaca_secret);
        if (ws_send_text(&ws, auth, strlen(auth)) != 0) {
            engine_feed_set_error(G, F_STOCKS, "auth send failed", 1);
            ws_close(&ws); sleep_ms(2000); continue;
        }
        const char *sub = "{\"action\":\"subscribe\",\"trades\":[\"SPY\",\"QQQ\"],\"quotes\":[\"SPY\",\"QQQ\"]}";
        if (ws_send_text(&ws, sub, strlen(sub)) != 0) {
            engine_feed_set_error(G, F_STOCKS, "subscribe send failed", 1);
            ws_close(&ws); sleep_ms(2000); continue;
        }
        engine_feed_set_connected(G, F_STOCKS, 1, "trades+quotes: SPY, QQQ (IEX)");
        backoff_ms = 1000;
        StockLocal st[2];
        memset(st, 0, sizeof(st));
        int auth_ok = 0;
        uint64_t last_ping = mono_ns();
        while (!G->shutting_down) {
            unsigned char *msg = NULL;
            size_t mlen = 0;
            int op = 0;
            int r = ws_recv_message(&ws, &msg, &mlen, &op, 1000);
            if (r < 0) {
                engine_feed_set_error(G, F_STOCKS, ws.err[0] ? ws.err : "connection lost", 1);
                break;
            }
            if (r == 0) {
                if (mono_ns() - last_ping > 15000000000ULL) { ws_ping(&ws); last_ping = mono_ns(); }
                continue;
            }
            if (op == 1 && msg) stocks_handle_json(G, st, (const char *)msg, mlen, &auth_ok);
            free(msg);
        }
        ws_close(&ws);
        if (!G->shutting_down) sleep_ms(2000);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Alpaca options indicative feed (MessagePack)                        */
/* ------------------------------------------------------------------ */

static void mp_encode_auth(MpBuf *b, const char *key, const char *secret) {
    mpbuf_map(b, 3);
    mpbuf_str(b, "action"); mpbuf_str(b, "auth");
    mpbuf_str(b, "key"); mpbuf_str(b, key);
    mpbuf_str(b, "secret"); mpbuf_str(b, secret);
}

static void mp_encode_sub(MpBuf *b, const char *action, char symbols[][40], int n) {
    mpbuf_map(b, 3);
    mpbuf_str(b, "action"); mpbuf_str(b, action);
    mpbuf_str(b, "quotes"); mpbuf_array(b, n);
    for (int i = 0; i < n; i++) mpbuf_str(b, symbols[i]);
    mpbuf_str(b, "trades"); mpbuf_array(b, n);
    for (int i = 0; i < n; i++) mpbuf_str(b, symbols[i]);
}

static void options_handle_mp(Engine *G, const unsigned char *data, size_t len) {
    JNode nodes[1024];
    JDOM dom;
    memset(&dom, 0, sizeof(dom));
    if (jdom_parse_msgpack(&dom, nodes, 1024, data, len) != 0) return;
    const JNode *root = &dom.nodes[dom.root];
    if (root->type != J_ARR) return;
    int n = jlen(root);
    for (int i = 0; i < n; i++) {
        const JNode *o = jidx(&dom, root, i);
        if (!o || o->type != J_OBJ) continue;
        char T[8];
        jget_str(&dom, o, "T", T, sizeof(T), "");
        if (strcmp(T, "q") == 0 || strcmp(T, "t") == 0) {
            char sym[48];
            jget_str(&dom, o, "S", sym, sizeof(sym), "");
            if (!sym[0]) continue;
            uint64_t ts = ts_from_field(&dom, o, "t");
            if (!ts) ts = now_ns();
            if (strcmp(T, "q") == 0) {
                double bp = jget_num(&dom, o, "bp", 0), ap = jget_num(&dom, o, "ap", 0);
                engine_ingest_option_quote(G, sym, bp, ap, 0, 0, 0, 0, 0, ts, 1);
            } else {
                double p = jget_num(&dom, o, "p", 0);
                engine_ingest_option_quote(G, sym, 0, 0, p, 0, 0, 0, 0, ts, 1);
            }
            engine_feed_note_msg(G, F_OPTIONS);
        } else if (strcmp(T, "success") == 0) {
            engine_feed_note_msg(G, F_OPTIONS);
        } else if (strcmp(T, "error") == 0) {
            char m[160];
            jget_str(&dom, o, "msg", m, sizeof(m), "options ws error");
            LOGW("alpaca options ws: %s", m);
            engine_feed_note_msg(G, F_OPTIONS);
        }
    }
}

static void options_send_subscribe(WsClient *ws, const char *action, char symbols[][40], int n) {
    MpBuf b;
    mpbuf_init(&b);
    mp_encode_sub(&b, action, symbols, n);
    ws_send_binary(ws, b.data, b.len);
    mpbuf_free(&b);
}

static void *options_thread(void *arg) {
    Engine *G = (Engine *)arg;
    int backoff_ms = 1000;
    for (;;) {
        if (G->shutting_down) break;
        WsClient ws;
        if (ws_connect(&ws, G->cfg->alpaca_options_ws, 12000) != 0) {
            char err[200];
            snprintf(err, sizeof(err), "connect: %s", ws.err);
            engine_feed_set_error(G, F_OPTIONS, err, 1);
            sleep_ms(backoff_ms);
            if (backoff_ms < 10000) backoff_ms *= 2;
            continue;
        }
        MpBuf auth;
        mpbuf_init(&auth);
        mp_encode_auth(&auth, G->cfg->alpaca_key, G->cfg->alpaca_secret);
        if (ws_send_binary(&ws, auth.data, auth.len) != 0) {
            mpbuf_free(&auth);
            engine_feed_set_error(G, F_OPTIONS, "auth send failed", 1);
            ws_close(&ws); sleep_ms(2000); continue;
        }
        mpbuf_free(&auth);
        engine_feed_set_connected(G, F_OPTIONS, 1, "indicative msgpack; awaiting option chain symbols");
        backoff_ms = 1000;

        char cur_syms[8][40];
        int cur_n = 0;
        uint64_t last_ping = mono_ns();
        uint64_t last_check = 0;
        int waiting_alerted = 0;
        while (!G->shutting_down) {
            uint64_t nowm = mono_ns();
            if (nowm - last_check > 700000000ULL) {
                last_check = nowm;
                char syms[8][40];
                int n = engine_option_symbols(G, syms, 8);
                if (n > 0) {
                    int changed = (n != cur_n);
                    for (int i = 0; i < n && !changed; i++) if (strcmp(syms[i], cur_syms[i]) != 0) changed = 1;
                    if (changed) {
                        if (cur_n > 0) options_send_subscribe(&ws, "unsubscribe", cur_syms, cur_n);
                        options_send_subscribe(&ws, "subscribe", syms, n);
                        memcpy(cur_syms, syms, sizeof(cur_syms));
                        cur_n = n;
                        char desc[256];
                        size_t u = 0;
                        desc[0] = '\0';
                        for (int i = 0; i < n && u + 42 < sizeof(desc); i++)
                            u += (size_t)snprintf(desc + u, sizeof(desc) - u, "%s%s", i ? "," : "", syms[i]);
                        pthread_mutex_lock(&G->mu);
                        if (F_OPTIONS < G->n_feeds) snprintf(G->feeds[F_OPTIONS].subscriptions, sizeof(G->feeds[F_OPTIONS].subscriptions), "quotes+trades: %s", desc);
                        G->options_data_ok = 1;
                        pthread_mutex_unlock(&G->mu);
                    }
                } else if (!waiting_alerted) {
                    waiting_alerted = 1;
                    LOGI("options feed waiting for option chain symbols from REST manager");
                }
            }
            unsigned char *msg = NULL;
            size_t mlen = 0;
            int op = 0;
            int r = ws_recv_message(&ws, &msg, &mlen, &op, 500);
            if (r < 0) {
                engine_feed_set_error(G, F_OPTIONS, ws.err[0] ? ws.err : "connection lost", 1);
                pthread_mutex_lock(&G->mu); G->options_data_ok = 0; pthread_mutex_unlock(&G->mu);
                break;
            }
            if (r == 0) {
                if (mono_ns() - last_ping > 15000000000ULL) { ws_ping(&ws); last_ping = mono_ns(); }
                continue;
            }
            if (op == 2) options_handle_mp(G, msg, mlen);
            else if (op == 1 && msg) {
                /* server error text (JSON array) */
                LOGW("alpaca options ws text: %.180s", (char *)msg);
            }
            free(msg);
        }
        ws_close(&ws);
        if (!G->shutting_down) sleep_ms(2000);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* REST: clock, account, stock snapshots, option chain                 */
/* ------------------------------------------------------------------ */

static void alpaca_rest_headers(Engine *G, char *buf, size_t cap, int content_json) {
    snprintf(buf, cap, "APCA-API-KEY-ID: %s\r\nAPCA-API-SECRET-KEY: %s\r\n%s",
             G->cfg->alpaca_key, G->cfg->alpaca_secret,
             content_json ? "Content-Type: application/json\r\n" : "");
}

static void rest_poll_clock(Engine *G) {
    char url[320], hdr[512];
    snprintf(url, sizeof(url), "%s/v2/clock", G->cfg->alpaca_base);
    alpaca_rest_headers(G, hdr, sizeof(hdr), 0);
    HttpResponse r;
    if (http_request("GET", url, hdr, NULL, 8, &r) != 0 || r.status != 200) {
        if (r.status == 401) LOGW("alpaca clock auth failed (HTTP 401)");
        else LOGD("clock poll failed status=%d err=%s", r.status, r.error);
        http_response_free(&r);
        return;
    }
    ParsedJson pj;
    if (pj_parse(&pj, r.body, r.len) == 0) {
        const JNode *o = &pj.dom.nodes[pj.dom.root];
        const JNode *io = jget(&pj.dom, o, "is_open");
        int is_open = jbool(io, 0);
        uint64_t nopen = ts_from_field(&pj.dom, o, "next_open");
        uint64_t nclose = ts_from_field(&pj.dom, o, "next_close");
        char status[128], ts[48];
        if (is_open) {
            format_ts_iso(nclose, ts, sizeof(ts));
            snprintf(status, sizeof(status), "OPEN until %s UTC", ts);
        } else {
            format_ts_iso(nopen, ts, sizeof(ts));
            snprintf(status, sizeof(status), "CLOSED - next open %s UTC", ts);
        }
        engine_update_market_clock(G, is_open, nopen, nclose, status);
        pj_free(&pj);
    }
    http_response_free(&r);
}

static void rest_poll_account(Engine *G) {
    char url[320], hdr[512];
    snprintf(url, sizeof(url), "%s/v2/account", G->cfg->alpaca_base);
    alpaca_rest_headers(G, hdr, sizeof(hdr), 0);
    HttpResponse r;
    if (http_request("GET", url, hdr, NULL, 8, &r) != 0 || r.status != 200) {
        char st[128];
        snprintf(st, sizeof(st), "Alpaca account error HTTP %d", r.status);
        engine_update_account(G, 0, 0, 0, st, 0);
        http_response_free(&r);
        return;
    }
    ParsedJson pj;
    if (pj_parse(&pj, r.body, r.len) == 0) {
        const JNode *o = &pj.dom.nodes[pj.dom.root];
        double equity = jget_num(&pj.dom, o, "equity", 0);
        double bp = jget_num(&pj.dom, o, "buying_power", 0);
        double obp = jget_num(&pj.dom, o, "options_buying_power", 0);
        int lvl = (int)jget_num(&pj.dom, o, "options_approved_level", 0);
        int trading_blocked = 0;
        char status[120];
        const JNode *tb = jget(&pj.dom, o, "trading_blocked");
        if (tb) trading_blocked = jbool(tb, 0);
        snprintf(status, sizeof(status), "paper account connected; options level %d%s", lvl,
                 trading_blocked ? " (TRADING BLOCKED)" : "");
        engine_update_account(G, equity, bp, obp, status, !trading_blocked);
        pj_free(&pj);
    }
    http_response_free(&r);
}

static void date_add_days(int days, char *out, size_t cap) {
    time_t t = time(NULL) + (time_t)days * 86400;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d", &tm);
}

static int date_diff_days(const char *from, const char *to) {
    struct tm a, b;
    memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b));
    if (!strptime(from, "%Y-%m-%d", &a) || !strptime(to, "%Y-%m-%d", &b)) return 0;
    time_t ta = timegm(&a), tb = timegm(&b);
    return (int)((tb - ta) / 86400);
}

static void today_utc(char *out, size_t cap) {
    date_add_days(0, out, cap);
}

typedef struct {
    char symbol[40];
    char expiration[16];
    double strike;
    char type;
    double open_interest;
} ChainCand;

static int fetch_contracts(Engine *G, int asset, char type, double spot, char exp_gte[16], char exp_lte[16],
                           ChainCand *out, int max_out) {
    char url[1024], hdr[512];
    double klo = spot * 0.996, khi = spot * 1.004;
    snprintf(url, sizeof(url),
             "%s/v2/options/contracts?underlying_symbols=%s&status=active&type=%s&expiration_date_gte=%s&expiration_date_lte=%s&strike_price_gte=%.2f&strike_price_lte=%.2f&limit=200",
             G->cfg->alpaca_base, g_assets[asset], type == 'C' ? "call" : "put",
             exp_gte, exp_lte, klo, khi);
    alpaca_rest_headers(G, hdr, sizeof(hdr), 0);
    HttpResponse r;
    if (http_request("GET", url, hdr, NULL, 12, &r) != 0 || r.status != 200) {
        LOGW("contracts fetch failed %s %c: HTTP %d %.100s", g_assets[asset], type, r.status, r.body ? r.body : r.error);
        http_response_free(&r);
        return 0;
    }
    int n = 0;
    ParsedJson pj;
    if (pj_parse(&pj, r.body, r.len) == 0) {
        const JNode *root = &pj.dom.nodes[pj.dom.root];
        const JNode *arr = jget(&pj.dom, root, "option_contracts");
        if (arr && arr->type == J_ARR) {
            int m = jlen(arr);
            for (int i = 0; i < m && n < max_out; i++) {
                const JNode *o = jidx(&pj.dom, arr, i);
                if (!o || o->type != J_OBJ) continue;
                const JNode *trad = jget(&pj.dom, o, "tradable");
                if (trad && !jbool(trad, 1)) continue;
                ChainCand *c = &out[n];
                memset(c, 0, sizeof(*c));
                jget_str(&pj.dom, o, "symbol", c->symbol, sizeof(c->symbol), "");
                jget_str(&pj.dom, o, "expiration_date", c->expiration, sizeof(c->expiration), "");
                c->strike = jget_num(&pj.dom, o, "strike_price", 0);
                c->type = type;
                c->open_interest = jget_num(&pj.dom, o, "open_interest", 0);
                if (c->symbol[0] && c->expiration[0] && c->strike > 0) n++;
            }
        }
        pj_free(&pj);
    }
    http_response_free(&r);
    return n;
}

static void rest_poll_stock_snapshots(Engine *G, int ingest) {
    const char *url = "https://data.alpaca.markets/v2/stocks/snapshots?symbols=SPY,QQQ&feed=iex";
    char hdr[512];
    alpaca_rest_headers(G, hdr, sizeof(hdr), 0);
    HttpResponse r;
    if (http_request("GET", url, hdr, NULL, 10, &r) != 0 || r.status != 200) {
        http_response_free(&r);
        return;
    }
    ParsedJson pj;
    if (pj_parse(&pj, r.body, r.len) == 0) {
        const JNode *root = &pj.dom.nodes[pj.dom.root];
        for (int idx = 0; idx < 2; idx++) {
            const char *sym = idx == 0 ? "SPY" : "QQQ";
            const JNode *o = jget(&pj.dom, root, sym);
            if (!o || o->type != J_OBJ) continue;
            const JNode *lt = jget(&pj.dom, o, "latestTrade");
            const JNode *lq = jget(&pj.dom, o, "latestQuote");
            const JNode *mb = jget(&pj.dom, o, "minuteBar");
            double last = 0, bid = 0, ask = 0, vb = 0, va = 0;
            uint64_t ts = 0;
            if (lt && lt->type == J_OBJ) {
                last = jget_num(&pj.dom, lt, "p", 0);
                ts = ts_from_field(&pj.dom, lt, "t");
            }
            if (lq && lq->type == J_OBJ) {
                bid = jget_num(&pj.dom, lq, "bp", 0);
                ask = jget_num(&pj.dom, lq, "ap", 0);
                vb = jget_num(&pj.dom, lq, "bs", 0);
                va = jget_num(&pj.dom, lq, "as", 0);
            }
            if (last <= 0 && mb && mb->type == J_OBJ) last = jget_num(&pj.dom, mb, "c", 0);
            if (last <= 0) continue;
            if (!ingest) {
                /* still useful: seed mark if engine has nothing yet */
                int asset = ASSET_SPY + idx;
                pthread_mutex_lock(&G->mu);
                int empty = (G->assets[asset].mark <= 0);
                pthread_mutex_unlock(&G->mu);
                if (!empty) continue;
            }
            Tick t;
            memset(&t, 0, sizeof(t));
            t.bid = bid; t.ask = ask; t.bid_qty = vb; t.ask_qty = va;
            t.last = last;
            t.mark = (bid > 0 && ask > 0) ? (bid + ask) * 0.5 : last;
            t.ts_ns = ts ? ts : now_ns();
            t.has_bid_ask = (bid > 0 && ask > 0);
            engine_ingest_tick(G, ASSET_SPY + idx, &t, now_ns(), 1);
        }
        pj_free(&pj);
    }
    http_response_free(&r);
}

static double get_spot(Engine *G, int asset) {
    pthread_mutex_lock(&G->mu);
    double m = G->assets[asset].mark;
    if (m <= 0) m = G->assets[asset].last;
    pthread_mutex_unlock(&G->mu);
    return m;
}

static double cand_dist(const ChainCand *c, double spot) {
    return fabs(c->strike - spot);
}

static void sort_cands_by_dist(ChainCand *c, int n, double spot) {
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (cand_dist(&c[j], spot) < cand_dist(&c[i], spot)) {
                ChainCand tmp = c[i]; c[i] = c[j]; c[j] = tmp;
            }
        }
    }
}

/* Alpaca's indicative option snapshot feed does not include greeks/IV for same-day
 * (0DTE) contracts. Synthesize them with a zero-rate Black-Scholes model using
 * the underlying's realized volatility and time remaining until the session close
 * so 0DTE contracts can still pass the delta/spread selection and edge gate. */
static void synth_0dte_greeks(Engine *G, int asset, double spot, double strike, char type,
                              double *delta, double *gamma, double *theta, double *vega, double *iv) {
    double vol = 0.20;
    double secs = 3600.0;
    pthread_mutex_lock(&G->mu);
    double vb = G->states[asset].vol_bps;
    uint64_t now = now_ns();
    uint64_t close = G->next_close_ns;
    pthread_mutex_unlock(&G->mu);
    if (vb > 0.02) {
        double ann = (vb / 10000.0) * sqrt(252.0 * 6.5 * 3600.0);
        if (ann > 0.05) vol = ann;
    }
    if (vol < 0.08) vol = 0.08;
    if (vol > 1.50) vol = 1.50;
    if (close > now) secs = (double)(close - now) / 1e9;
    if (secs < 60.0) secs = 60.0;
    if (secs > 8.0 * 3600.0) secs = 8.0 * 3600.0;
    double T = secs / (365.0 * 24.0 * 3600.0);
    double sqrtT = sqrt(T);
    if (strike <= 0.0 || spot <= 0.0 || sqrtT <= 0.0) return;
    double d1 = (log(spot / strike) + 0.5 * vol * vol * T) / (vol * sqrtT);
    double d2 = d1 - vol * sqrtT;
    double nd1 = 0.5 * (1.0 + erf(d1 / sqrt(2.0)));
    double pdf = exp(-0.5 * d1 * d1) / sqrt(2.0 * 3.14159265358979323846);
    double g = pdf / (spot * vol * sqrtT);
    double th = -(spot * pdf * vol / (2.0 * sqrtT)) / 365.0;
    *delta = (type == 'C') ? nd1 : (nd1 - 1.0);
    *gamma = g;
    *theta = th;
    *vega = spot * pdf * sqrtT / 100.0;
    *iv = vol;
    (void)d2;
}

static void rest_refresh_chain_asset(Engine *G, int asset, double spot) {
    if (spot <= 0) return;
    char today[16], exp_gte[16], exp_lte[16];
    today_utc(today, sizeof(today));
    int target_dte = G->cfg->option_target_dte;
    if (target_dte < 0) target_dte = 0;
    date_add_days(target_dte, exp_gte, sizeof(exp_gte));
    if (target_dte == 0) {
        /* Strict same-session 0DTE: query only today's expiration. */
        date_add_days(0, exp_lte, sizeof(exp_lte));
    } else {
        date_add_days(target_dte + 7, exp_lte, sizeof(exp_lte));
    }

    ChainCand cands[2][80];
    int nc[2] = {0, 0};
    static const char types[2] = {'C', 'P'};
    for (int k = 0; k < 2; k++) {
        nc[k] = fetch_contracts(G, asset, types[k], spot, exp_gte, exp_lte, cands[k], 80);
        if (nc[k] == 0 && target_dte > 0) {
            /* widen window if the target DTE lands on a holiday/weekend gap */
            date_add_days(1, exp_gte, sizeof(exp_gte));
            date_add_days(target_dte + 12, exp_lte, sizeof(exp_lte));
            nc[k] = fetch_contracts(G, asset, types[k], spot, exp_gte, exp_lte, cands[k], 80);
        }
    }
    if (nc[0] == 0 && nc[1] == 0) {
        if (target_dte == 0) {
            LOGW("option chain %s: no 0DTE contracts for %s (market may be closed/holiday)", g_assets[asset], today);
            engine_clear_option_contracts(G, asset);
        } else {
            LOGW("option chain %s: no contracts returned", g_assets[asset]);
        }
        return;
    }
    /* Find the selected expiration. For 0DTE only today's expiration is allowed;
       for longer target DTE require a future expiration and pick the nearest. */
    char min_exp[16] = "";
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < nc[k]; i++) {
            const char *exp = cands[k][i].expiration;
            if (target_dte == 0) {
                if (strcmp(exp, today) != 0) continue;
            } else {
                if (strcmp(exp, today) <= 0) continue;
            }
            if (!min_exp[0] || strcmp(exp, min_exp) < 0) snprintf(min_exp, sizeof(min_exp), "%s", exp);
        }
    }
    if (!min_exp[0]) {
        if (target_dte == 0) {
            LOGW("option chain %s: no same-day expiry in candidate set for %s", g_assets[asset], today);
            engine_clear_option_contracts(G, asset);
        }
        return;
    }
    /* collect near-the-money contracts for the selected expiry, sort by distance to spot */
    ChainCand chosen[2][8];
    int nch[2] = {0, 0};
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < nc[k]; i++) {
            if (strcmp(cands[k][i].expiration, min_exp) != 0) continue;
            if (nch[k] < 8) chosen[k][nch[k]++] = cands[k][i];
        }
        sort_cands_by_dist(chosen[k], nch[k], spot);
    }
    /* Build snapshot request of up to 6 nearest contracts per side */
    char syms[12][40];
    int ns = 0;
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < nch[k] && i < 5; i++) {
            if (ns < 12) snprintf(syms[ns++], 40, "%s", chosen[k][i].symbol);
        }
    }
    if (ns == 0) return;
    char slist[520];
    size_t u = 0;
    for (int i = 0; i < ns; i++) u += (size_t)snprintf(slist + u, sizeof(slist) - u, "%s%s", i ? "," : "", syms[i]);
    char url[768], hdr[512];
    snprintf(url, sizeof(url), "https://data.alpaca.markets/v1beta1/options/snapshots?symbols=%s&feed=%s",
             slist, G->cfg->alpaca_options_feed);
    alpaca_rest_headers(G, hdr, sizeof(hdr), 0);
    HttpResponse r;
    if (http_request("GET", url, hdr, NULL, 12, &r) != 0 || r.status != 200) {
        LOGW("option snapshots %s failed: HTTP %d %.100s", g_assets[asset], r.status, r.body ? r.body : r.error);
        http_response_free(&r);
        return;
    }
    ParsedJson pj;
    if (pj_parse(&pj, r.body, r.len) != 0) { http_response_free(&r); return; }
    const JNode *root = &pj.dom.nodes[pj.dom.root];
    const JNode *snaps = jget(&pj.dom, root, "snapshots");
    if (!snaps || snaps->type != J_OBJ) { pj_free(&pj); http_response_free(&r); return; }

    int found_any = 0;
    for (int k = 0; k < 2; k++) {
        int slot = k; /* slot 0 call, slot 1 put */
        OptionContract best;
        memset(&best, 0, sizeof(best));
        double best_score = 1e300;
        for (int i = 0; i < nch[k] && i < 5; i++) {
            ChainCand *cc = &chosen[k][i];
            const JNode *sn = jget(&pj.dom, snaps, cc->symbol);
            if (!sn || sn->type != J_OBJ) continue;
            const JNode *lq = jget(&pj.dom, sn, "latestQuote");
            const JNode *lt = jget(&pj.dom, sn, "latestTrade");
            const JNode *gk = jget(&pj.dom, sn, "greeks");
            double bp = 0, ap = 0, bs = 0, as = 0, last = 0, delta = 0, gamma = 0, theta = 0, vega = 0, iv = 0;
            uint64_t qts = 0;
            if (lq && lq->type == J_OBJ) {
                bp = jget_num(&pj.dom, lq, "bp", 0);
                ap = jget_num(&pj.dom, lq, "ap", 0);
                bs = jget_num(&pj.dom, lq, "bs", 0);
                as = jget_num(&pj.dom, lq, "as", 0);
                qts = ts_from_field(&pj.dom, lq, "t");
            }
            if (lt && lt->type == J_OBJ) last = jget_num(&pj.dom, lt, "p", 0);
            int has_gk = 0;
            if (gk && gk->type == J_OBJ) {
                has_gk = 1;
                delta = jget_num(&pj.dom, gk, "delta", 0);
                gamma = jget_num(&pj.dom, gk, "gamma", 0);
                theta = jget_num(&pj.dom, gk, "theta", 0);
                vega = jget_num(&pj.dom, gk, "vega", 0);
            }
            iv = jget_num(&pj.dom, sn, "impliedVolatility", 0);
            if (bp <= 0 || ap <= 0 || ap < bp) continue;
            if (target_dte == 0 && (!has_gk || fabs(delta) < 1e-9)) {
                synth_0dte_greeks(G, asset, spot, cc->strike, (k == 0) ? 'C' : 'P',
                                  &delta, &gamma, &theta, &vega, &iv);
            }
            if (fabs(delta) < 0.15 || fabs(delta) > 0.90) continue;
            double mid = (bp + ap) * 0.5;
            double spread_bps = (ap - bp) / mid * 10000.0;
            double moneyness_bps = fabs(cc->strike - spot) / spot * 10000.0;
            double score = spread_bps + fabs(fabs(delta) - 0.50) * 250.0 + moneyness_bps * 0.6;
            if (score < best_score) {
                best_score = score;
                memset(&best, 0, sizeof(best));
                best.valid = 1;
                snprintf(best.symbol, sizeof(best.symbol), "%s", cc->symbol);
                snprintf(best.underlying, sizeof(best.underlying), "%s", g_assets[asset]);
                best.type = (k == 0) ? 'C' : 'P';
                best.strike = cc->strike;
                snprintf(best.expiry, sizeof(best.expiry), "%s", cc->expiration);
                best.dte = date_diff_days(today, cc->expiration);
                best.bid = bp; best.ask = ap; best.last = last; best.mid = mid;
                best.delta = delta; best.gamma = gamma; best.theta = theta; best.vega = vega; best.iv = iv;
                best.open_interest = cc->open_interest;
                best.spread_pct = spread_bps / 100.0;
                best.quote_ts_ns = qts ? qts : now_ns();
                best.quote_source = 2;
                best.quote_count = 1;
                (void)bs; (void)as;
            }
        }
        if (best.valid) {
            /* if stream already updated this symbol, keep engine's newer quote; function handles it */
            engine_set_option_contract(G, asset, slot, &best);
            found_any = 1;
        }
    }
    if (found_any) {
        pthread_mutex_lock(&G->mu);
        G->options_chain_refresh_ns = now_ns();
        pthread_mutex_unlock(&G->mu);
        LOGI("chain %s refreshed: expiry %s spot %.2f", g_assets[asset], min_exp, spot);
    } else {
        LOGW("chain %s: no usable quoted near-ATM contracts for %s", g_assets[asset], min_exp);
    }
    pj_free(&pj);
    http_response_free(&r);
}

static void *rest_thread(void *arg) {
    Engine *G = (Engine *)arg;
    uint64_t last_clock = 0, last_acct = 0, last_chain = 0, last_snap = 0;
    int clock_fail = 0, acct_fail = 0;
    int rest_connected = 0;
    for (;;) {
        if (G->shutting_down) break;
        uint64_t now = mono_ns();
        if (now - last_clock >= 2000000000ULL) {
            last_clock = now;
            rest_poll_clock(G);
            if (G->clock_valid) {
                if (!rest_connected) { rest_connected = 1; engine_feed_set_connected(G, F_REST, 1, "clock/account/chain REST"); }
                clock_fail = 0;
            } else if (++clock_fail >= 3) {
                engine_feed_set_error(G, F_REST, "clock REST unavailable", 0);
            }
        }
        if (now - last_acct >= 12000000000ULL) {
            last_acct = now;
            rest_poll_account(G);
            if (G->options_account_ok) acct_fail = 0;
            else if (++acct_fail == 3) LOGW("Alpaca account sync failing: %s", G->options_account_status);
            engine_feed_note_msg(G, F_REST);
        }
        if (now - last_snap >= 30000000000ULL) {
            last_snap = now;
            rest_poll_stock_snapshots(G, 0);
        }
        if (now - last_chain >= (uint64_t)G->cfg->option_chain_refresh_sec * 1000000000ULL) {
            last_chain = now;
            /* Ensure we have spot for both names */
            double s_spy = get_spot(G, ASSET_SPY);
            double s_qqq = get_spot(G, ASSET_QQQ);
            if (s_spy <= 0 || s_qqq <= 0) rest_poll_stock_snapshots(G, 0);
            s_spy = get_spot(G, ASSET_SPY);
            s_qqq = get_spot(G, ASSET_QQQ);
            if (s_spy <= 0) s_spy = 736.11;
            if (s_qqq <= 0) s_qqq = 674.69;
            rest_refresh_chain_asset(G, ASSET_SPY, s_spy);
            rest_refresh_chain_asset(G, ASSET_QQQ, s_qqq);
            engine_feed_note_msg(G, F_REST);
        }
        sleep_ms(250);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Start                                                               */
/* ------------------------------------------------------------------ */

void feeds_start(Engine *G) {
    pthread_t t1, t2, t3, t4;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&t1, &attr, kraken_thread, G);
    pthread_create(&t2, &attr, stocks_thread, G);
    pthread_create(&t3, &attr, options_thread, G);
    pthread_create(&t4, &attr, rest_thread, G);
    pthread_attr_destroy(&attr);
}
