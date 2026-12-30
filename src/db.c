#include "db.h"
#include "util.h"
#include "strategy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>
#include <libpq-fe.h>

#define DB_QUEUE_MAX 16384

static char g_db_url[512];
static char g_db_url_saved[512];
static pthread_mutex_t g_qmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_qcv = PTHREAD_COND_INITIALIZER;
static char *g_q[DB_QUEUE_MAX];
static int g_qhead = 0, g_qtail = 0, g_qcount = 0;
static int g_db_running = 0;
static int g_db_connected = 0;
static pthread_t g_db_thread;
static uint64_t g_db_dropped = 0;

static const char *asset_keys[ASSET_COUNT] = {"BTC", "ETH", "SOL", "SPY", "QQQ"};

static void sql_escape_buf(char *out, size_t cap, const char *in) {
    if (!out || cap == 0) return;
    if (!in) { out[0] = '\0'; return; }
    size_t o = 0;
    for (const char *p = in; *p && o + 3 < cap; p++) {
        if (*p == '\'') { out[o++] = '\''; out[o++] = '\''; }
        else if (*p == '\0') break;
        else if ((unsigned char)*p < 0x20 && *p != '\n' && *p != '\t' && *p != '\r') out[o++] = ' ';
        else out[o++] = *p;
    }
    out[o] = '\0';
}

static void sb_lit(StrBuf *sb, const char *s) {
    char tmp[8192];
    sql_escape_buf(tmp, sizeof(tmp), s ? s : "");
    sb_append_ch(sb, '\'');
    sb_append(sb, tmp);
    sb_append_ch(sb, '\'');
}

static void enqueue_owned(char *sql) {
    pthread_mutex_lock(&g_qmu);
    if (g_qcount >= DB_QUEUE_MAX) {
        free(sql);
        g_db_dropped++;
        pthread_mutex_unlock(&g_qmu);
        return;
    }
    g_q[g_qtail] = sql;
    g_qtail = (g_qtail + 1) % DB_QUEUE_MAX;
    g_qcount++;
    pthread_cond_signal(&g_qcv);
    pthread_mutex_unlock(&g_qmu);
}

static void enqueue_sb(StrBuf *sb) {
    if (!sb->data) { sb_free(sb); return; }
    char *sql = strdup(sb->data);
    sb_free(sb);
    if (sql) enqueue_owned(sql);
}

void db_save_order(const char *order_uid, const char *trade_uid, int asset,
                   const char *venue, const char *symbol, const char *side, double qty,
                   const char *order_type, double limit_price, const char *status,
                   double filled_qty, double avg_fill_price, const char *broker_id,
                   uint64_t ts_ns, const char *raw_json) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO orders(order_uid,trade_uid,asset,venue,symbol,side,qty,order_type,limit_price,status,filled_qty,avg_fill_price,broker_id,ts,raw) VALUES (");
    sb_lit(&sb, order_uid);
    sb_append(&sb, ",");
    if (trade_uid && *trade_uid) sb_lit(&sb, trade_uid); else sb_append(&sb, "NULL");
    sb_append(&sb, ",");
    sb_lit(&sb, asset >= 0 && asset < ASSET_COUNT ? asset_keys[asset] : "UNK");
    sb_append(&sb, ","); sb_lit(&sb, venue);
    sb_append(&sb, ","); sb_lit(&sb, symbol);
    sb_append(&sb, ","); sb_lit(&sb, side);
    sb_printf(&sb, ",%.10g,", qty);
    sb_lit(&sb, order_type);
    sb_printf(&sb, ",%.10g,", limit_price);
    sb_lit(&sb, status);
    sb_printf(&sb, ",%.10g,%.10g,", filled_qty, avg_fill_price);
    if (broker_id && *broker_id) sb_lit(&sb, broker_id); else sb_append(&sb, "NULL");
    sb_printf(&sb, ",to_timestamp(%.6f),", (double)ts_ns / 1e9);
    if (raw_json && *raw_json) { sb_lit(&sb, raw_json); sb_append(&sb, "::jsonb"); } else sb_append(&sb, "'{}'::jsonb");
    sb_append(&sb, ") ON CONFLICT (order_uid) DO NOTHING;");
    enqueue_sb(&sb);
}

void db_save_trade(const TradeRecord *t, double entry_threshold) {
    StrBuf sb; sb_init(&sb);
    StrBuf meta; sb_init(&meta);
    sb_append(&meta, "{");
    sb_printf(&meta, "\"entry_threshold\":%.8g,\"entry_notional\":%.8g,\"arm\":%d,\"regime\":%d,\"param_epoch\":%d,\"probe\":%s,",
              entry_threshold, t->entry_notional, t->arm, t->regime, t->param_epoch, t->probe ? "true" : "false");
    sb_append(&meta, "\"entry_comps\":[");
    for (int i = 0; i < COMP_COUNT; i++) sb_printf(&meta, "%s%.8g", i ? "," : "", t->entry_comps[i]);
    sb_append(&meta, "]}");

    sb_append(&sb, "INSERT INTO trades(trade_uid,asset,venue,strategy,agent,side,qty,entry_price,exit_price,entry_ts,exit_ts,hold_ms,pnl_gross,fees,pnl_net,return_pct,entry_score,exit_score,exit_reason,probe,option_symbol,meta) VALUES (");
    sb_lit(&sb, t->uid);
    sb_append(&sb, ",");
    sb_lit(&sb, t->asset >= 0 && t->asset < ASSET_COUNT ? asset_keys[t->asset] : "UNK");
    sb_append(&sb, ","); sb_lit(&sb, t->venue);
    sb_append(&sb, ","); sb_lit(&sb, t->strategy);
    sb_append(&sb, ","); sb_lit(&sb, t->agent);
    sb_append(&sb, ","); sb_lit(&sb, t->side > 0 ? "buy" : "sell");
    sb_printf(&sb, ",%.10g,%.10g,%.10g,to_timestamp(%.6f),to_timestamp(%.6f),%llu,%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,",
              t->qty, t->entry_price, t->exit_price, (double)t->entry_ns / 1e9, (double)t->exit_ns / 1e9,
              (unsigned long long)t->hold_ms, t->pnl_gross, t->fees, t->pnl_net, t->return_pct,
              t->entry_score, t->exit_score);
    sb_lit(&sb, t->exit_reason);
    sb_append(&sb, ",");
    sb_append(&sb, t->probe ? "true" : "false");
    sb_append(&sb, ",");
    if (t->option_symbol[0]) sb_lit(&sb, t->option_symbol); else sb_append(&sb, "NULL");
    sb_append(&sb, ",");
    sb_lit(&sb, meta.data ? meta.data : "{}");
    sb_append(&sb, "::jsonb) ON CONFLICT (trade_uid) DO NOTHING;");
    sb_free(&meta);
    enqueue_sb(&sb);
}

void db_save_signal(int asset, const SignalLog *s, const char *strategy, const char *note) {
    (void)strategy;
    StrBuf sb; sb_init(&sb);
    StrBuf feat; sb_init(&feat);
    sb_append(&feat, "{");
    sb_append(&feat, "\"strategy\":");
    sb_append_json_str(&feat, strategy ? strategy : "");
    sb_append(&feat, ",\"note\":");
    sb_append_json_str(&feat, note ? note : "");
    sb_append(&feat, ",\"comps\":[");
    for (int i = 0; i < COMP_COUNT; i++) sb_printf(&feat, "%s%.8g", i ? "," : "", s->comps[i]);
    sb_append(&feat, "],\"features\":[");
    for (int i = 0; i < 8; i++) sb_printf(&feat, "%s%.8g", i ? "," : "", s->features[i]);
    sb_append(&feat, "]}");
    sb_append(&sb, "INSERT INTO signals(ts,asset,agent,indicator,score,threshold,edge_bps,cost_bps,action,regime,features) VALUES (");
    sb_printf(&sb, "to_timestamp(%.6f),", (double)s->ts_ns / 1e9);
    sb_lit(&sb, asset >= 0 && asset < ASSET_COUNT ? asset_keys[asset] : "UNK");
    sb_append(&sb, ","); sb_lit(&sb, s->agent);
    sb_append(&sb, ","); sb_lit(&sb, s->indicator);
    sb_printf(&sb, ",%.10g,%.10g,%.10g,%.10g,", s->score, s->threshold, s->edge_bps, s->cost_bps);
    sb_lit(&sb, s->action == ACT_LONG ? "LONG" : (s->action == ACT_SHORT ? "SHORT" : "HOLD"));
    sb_append(&sb, ","); sb_lit(&sb, s->regime);
    sb_append(&sb, ","); sb_lit(&sb, feat.data ? feat.data : "{}");
    sb_append(&sb, "::jsonb);");
    sb_free(&feat);
    enqueue_sb(&sb);
}

void db_save_alert(const Alert *a) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO alerts(ts,severity,source,title,message) VALUES (");
    sb_printf(&sb, "to_timestamp(%.6f),", (double)a->ts_ns / 1e9);
    sb_lit(&sb, a->severity); sb_append(&sb, ",");
    sb_lit(&sb, a->source); sb_append(&sb, ",");
    sb_lit(&sb, a->title); sb_append(&sb, ",");
    sb_lit(&sb, a->message);
    sb_append(&sb, ");");
    enqueue_sb(&sb);
}

void db_save_equity(const EquityPoint *e, double crypto_realized, double options_realized,
                    double crypto_unrealized, double options_unrealized, double fees,
                    double exposure, const char *meta_json) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO equity_snapshots(ts,crypto_equity,options_equity,total_equity,crypto_realized,options_realized,crypto_unrealized,options_unrealized,fees,exposure,meta) VALUES (");
    sb_printf(&sb, "to_timestamp(%.6f),%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,",
              (double)e->ts_ns / 1e9, e->crypto_equity, e->options_equity, e->total_equity,
              crypto_realized, options_realized, crypto_unrealized, options_unrealized, fees, exposure);
    sb_lit(&sb, meta_json && *meta_json ? meta_json : "{}");
    sb_append(&sb, "::jsonb);");
    enqueue_sb(&sb);
}

void db_save_agent_run(const char *agent, const char *kind, const char *status,
                       uint64_t latency_us, const char *summary, const char *metrics_json) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO agent_runs(agent,kind,status,latency_us,summary,metrics) VALUES (");
    sb_lit(&sb, agent); sb_append(&sb, ",");
    sb_lit(&sb, kind); sb_append(&sb, ",");
    sb_lit(&sb, status);
    sb_printf(&sb, ",%llu,", (unsigned long long)latency_us);
    sb_lit(&sb, summary ? summary : "");
    sb_append(&sb, ",");
    sb_lit(&sb, metrics_json && *metrics_json ? metrics_json : "{}");
    sb_append(&sb, "::jsonb);");
    enqueue_sb(&sb);
}

void db_save_memory(const char *agent, const char *type, const char *content,
                    double importance, const char *tags_csv, const char *meta_json) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO agent_memory(agent,memory_type,content,importance,tags,meta) VALUES (");
    sb_lit(&sb, agent); sb_append(&sb, ",");
    sb_lit(&sb, type); sb_append(&sb, ",");
    sb_lit(&sb, content); sb_append(&sb, ",");
    sb_printf(&sb, "%.6g,", importance);
    if (tags_csv && *tags_csv) {
        sb_append(&sb, "string_to_array(");
        sb_lit(&sb, tags_csv);
        sb_append(&sb, ", ',')");
    } else {
        sb_append(&sb, "'{}'::text[]");
    }
    sb_append(&sb, ",");
    sb_lit(&sb, meta_json && *meta_json ? meta_json : "{}");
    sb_append(&sb, "::jsonb);");
    enqueue_sb(&sb);
}

void db_save_reflection(const Reflection *r, const char *trigger,
                        const char *prompt_summary, const char *response_json, const char *error) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO ai_reflections(ts,model,agent,trigger,prompt_summary,response,applied,error) VALUES (");
    sb_printf(&sb, "to_timestamp(%.6f),", (double)r->ts_ns / 1e9);
    sb_lit(&sb, r->model); sb_append(&sb, ",");
    sb_lit(&sb, r->agent); sb_append(&sb, ",");
    sb_lit(&sb, trigger); sb_append(&sb, ",");
    sb_lit(&sb, prompt_summary ? prompt_summary : "");
    sb_append(&sb, ",");
    if (response_json && *response_json) { sb_lit(&sb, response_json); sb_append(&sb, "::jsonb"); }
    else sb_append(&sb, "NULL");
    sb_append(&sb, ",");
    sb_append(&sb, r->applied ? "true" : "false");
    sb_append(&sb, ",");
    if (error && *error) sb_lit(&sb, error); else sb_append(&sb, "NULL");
    sb_append(&sb, ");");
    enqueue_sb(&sb);
}

void db_save_policy(int asset, const Policy *p) {
    StrBuf js; sb_init(&js);
    policy_to_json(&js, p);
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO policies(asset,params,version) VALUES (");
    sb_lit(&sb, asset >= 0 && asset < ASSET_COUNT ? asset_keys[asset] : "UNK");
    sb_append(&sb, ",");
    sb_lit(&sb, js.data ? js.data : "{}");
    sb_printf(&sb, "::jsonb,%d) ON CONFLICT (asset) DO UPDATE SET params=EXCLUDED.params, version=EXCLUDED.version, updated_at=now();", p->version);
    sb_free(&js);
    enqueue_sb(&sb);
}

void db_backup_policies(void) {
    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, "DROP TABLE IF EXISTS policies_backup; CREATE TABLE policies_backup AS TABLE policies;");
    enqueue_sb(&sb);
}

void db_save_agent_perf(const Agent *a) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO agent_performance(agent,kind,runs,trades,wins,losses,gross_pnl,net_pnl,fees,avg_latency_us,max_drawdown,last_summary,updated_at) VALUES (");
    sb_lit(&sb, a->name); sb_append(&sb, ",");
    sb_lit(&sb, a->kind == AGENT_AI ? "ai" : "deterministic"); sb_append(&sb, ",");
    sb_printf(&sb, "%llu,%ld,%ld,%ld,%.10g,%.10g,%.10g,%.10g,%.10g,",
              (unsigned long long)a->runs, a->trades, a->wins, a->losses,
              a->gross_pnl, a->net_pnl, a->fees, a->avg_latency_us, a->max_dd);
    sb_lit(&sb, a->last_summary);
    sb_append(&sb, ",now()) ON CONFLICT (agent) DO UPDATE SET kind=EXCLUDED.kind, runs=EXCLUDED.runs, trades=EXCLUDED.trades, wins=EXCLUDED.wins, losses=EXCLUDED.losses, gross_pnl=EXCLUDED.gross_pnl, net_pnl=EXCLUDED.net_pnl, fees=EXCLUDED.fees, avg_latency_us=EXCLUDED.avg_latency_us, max_drawdown=EXCLUDED.max_drawdown, last_summary=EXCLUDED.last_summary, updated_at=now();");
    enqueue_sb(&sb);
}

void db_save_contract(int asset, const OptionContract *c) {
    (void)asset;
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO option_contracts(symbol,underlying,option_type,strike,expiration,bid,ask,last,delta,iv,theta,quote_ts,active,updated_at) VALUES (");
    sb_lit(&sb, c->symbol); sb_append(&sb, ",");
    sb_lit(&sb, c->underlying); sb_append(&sb, ",");
    char tmp[2] = { c->type ? c->type : 'C', 0 };
    sb_lit(&sb, tmp); sb_append(&sb, ",");
    sb_printf(&sb, "%.10g,", c->strike);
    sb_lit(&sb, c->expiry); sb_append(&sb, ",");
    sb_printf(&sb, "%.10g,%.10g,%.10g,%.10g,%.10g,%.10g,", c->bid, c->ask, c->last, c->delta, c->iv, c->theta);
    if (c->quote_ts_ns) sb_printf(&sb, "to_timestamp(%.6f),", (double)c->quote_ts_ns / 1e9);
    else sb_append(&sb, "NULL,");
    sb_append(&sb, "true,now()) ON CONFLICT (symbol) DO UPDATE SET bid=EXCLUDED.bid, ask=EXCLUDED.ask, last=EXCLUDED.last, delta=EXCLUDED.delta, iv=EXCLUDED.iv, theta=EXCLUDED.theta, quote_ts=EXCLUDED.quote_ts, active=true, updated_at=now();");
    enqueue_sb(&sb);
}

void db_save_system_state(const char *key, const char *json) {
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO system_state(key,value,updated_at) VALUES (");
    sb_lit(&sb, key); sb_append(&sb, ",");
    sb_lit(&sb, json ? json : "{}");
    sb_append(&sb, "::jsonb,now()) ON CONFLICT (key) DO UPDATE SET value=EXCLUDED.value, updated_at=now();");
    enqueue_sb(&sb);
}

void db_save_market_sample(int asset, const AssetInfo *ai, const StrategyState *st) {
    StrBuf ex; sb_init(&ex);
    sb_printf(&ex, "{\"spread_bps\":%.6g,\"vol_bps\":%.6g,\"edge_bps\":%.6g,\"cost_bps\":%.6g,\"tick_count\":%llu}",
              st->spread_bps, st->vol_bps, st->last_edge_bps, st->last_cost_bps,
              (unsigned long long)ai->tick_count);
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "INSERT INTO market_samples(ts,asset,price,bid,ask,score,regime,extra) VALUES (");
    sb_printf(&sb, "now(),");
    sb_lit(&sb, asset >= 0 && asset < ASSET_COUNT ? asset_keys[asset] : "UNK");
    sb_printf(&sb, ",%.10g,%.10g,%.10g,%.10g,", ai->mark, ai->bid, ai->ask, st->last_score);
    sb_lit(&sb, st->regime_name);
    sb_append(&sb, ",");
    sb_lit(&sb, ex.data ? ex.data : "{}");
    sb_append(&sb, "::jsonb);");
    sb_free(&ex);
    enqueue_sb(&sb);
}

/* ------------------------------------------------------------------ */
/* Writer thread                                                       */
/* ------------------------------------------------------------------ */

static PGconn *db_connect_new(const char *url) {
    PGconn *c = PQconnectdb(url);
    if (!c) return NULL;
    if (PQstatus(c) != CONNECTION_OK) {
        LOGE("postgres connect failed: %s", PQerrorMessage(c));
        PQfinish(c);
        return NULL;
    }
    PQexec(c, "SET TIME ZONE 'UTC'");
    return c;
}

static void *db_thread_fn(void *arg) {
    (void)arg;
    PGconn *conn = NULL;
    char *batch[128];
    for (;;) {
        pthread_mutex_lock(&g_qmu);
        while (g_db_running && g_qcount == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 100000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_qcv, &g_qmu, &ts);
        }
        if (!g_db_running && g_qcount == 0) { pthread_mutex_unlock(&g_qmu); break; }
        int n = 0;
        while (g_qcount > 0 && n < 128) {
            batch[n++] = g_q[g_qhead];
            g_q[g_qhead] = NULL;
            g_qhead = (g_qhead + 1) % DB_QUEUE_MAX;
            g_qcount--;
        }
        pthread_mutex_unlock(&g_qmu);
        if (n == 0) continue;

        if (!conn) {
            conn = db_connect_new(g_db_url);
            g_db_connected = conn != NULL;
            if (!conn) {
                for (int i = 0; i < n; i++) free(batch[i]);
                sleep_ms(1500);
                continue;
            }
        }
        PGresult *r = PQexec(conn, "BEGIN");
        if (PQstatus(conn) != CONNECTION_OK) {
            PQclear(r);
            PQfinish(conn); conn = NULL; g_db_connected = 0;
            for (int i = 0; i < n; i++) free(batch[i]);
            continue;
        }
        PQclear(r);
        for (int i = 0; i < n; i++) {
            PGresult *res = PQexec(conn, batch[i]);
            ExecStatusType st = res ? PQresultStatus(res) : PGRES_FATAL_ERROR;
            if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
                LOGW("db sql error: %s | sql=%.180s", PQerrorMessage(conn), batch[i]);
            }
            if (res) PQclear(res);
            if (PQstatus(conn) != CONNECTION_OK) {
                PQfinish(conn); conn = NULL; g_db_connected = 0;
                break;
            }
        }
        if (conn) {
            PGresult *cr = PQexec(conn, "COMMIT");
            if (cr) PQclear(cr);
        }
        for (int i = 0; i < n; i++) free(batch[i]);
    }
    if (conn) PQfinish(conn);
    g_db_connected = 0;
    return NULL;
}

void db_start(Config *cfg) {
    if (g_db_running) return;
    snprintf(g_db_url, sizeof(g_db_url), "%s", cfg->database_url);
    g_db_running = 1;
    pthread_create(&g_db_thread, NULL, db_thread_fn, NULL);
    pthread_detach(g_db_thread);
}

void db_stop(void) {
    pthread_mutex_lock(&g_qmu);
    g_db_running = 0;
    pthread_cond_broadcast(&g_qcv);
    pthread_mutex_unlock(&g_qmu);
    /* give writer a moment to flush */
    for (int i = 0; i < 30; i++) {
        pthread_mutex_lock(&g_qmu);
        int c = g_qcount;
        pthread_mutex_unlock(&g_qmu);
        if (c == 0) break;
        sleep_ms(50);
    }
}

int db_is_connected(void) { return g_db_connected; }

/* ------------------------------------------------------------------ */
/* Bootstrap (schema + load state)                                     */
/* ------------------------------------------------------------------ */

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    if (out_len) *out_len = n;
    return buf;
}

static int asset_from_key(const char *k) {
    for (int i = 0; i < ASSET_COUNT; i++) if (strcmp(k, asset_keys[i]) == 0) return i;
    return -1;
}

int db_bootstrap(Config *cfg, Policy policies[ASSET_COUNT],
                 KnowledgeItem *knowledge, int *n_knowledge, int max_knowledge) {
    snprintf(g_db_url_saved, sizeof(g_db_url_saved), "%s", cfg->database_url);
    PGconn *conn = db_connect_new(cfg->database_url);
    if (!conn) return -1;

    size_t slen = 0;
    char *schema = read_file_all("sql/schema.sql", &slen);
    if (schema) {
        PGresult *r = PQexec(conn, schema);
        if (!r || (PQresultStatus(r) != PGRES_COMMAND_OK && PQresultStatus(r) != PGRES_TUPLES_OK)) {
            LOGW("schema apply warning: %s", PQerrorMessage(conn));
        }
        if (r) PQclear(r);
        free(schema);
    } else {
        LOGW("sql/schema.sql not found; assuming schema already exists");
    }

    PGresult *rp = PQexec(conn, "SELECT asset, params::text FROM policies");
    if (rp && PQresultStatus(rp) == PGRES_TUPLES_OK) {
        int rows = PQntuples(rp);
        for (int i = 0; i < rows; i++) {
            const char *ak = PQgetvalue(rp, i, 0);
            const char *js = PQgetvalue(rp, i, 1);
            int a = asset_from_key(ak);
            if (a < 0 || !js) continue;
            Policy tmp;
            if (policy_from_json(a, js, &tmp) == 0) {
                policies[a] = tmp;
                LOGI("loaded persisted policy %s v%d trades=%ld net=%.2f", ak, tmp.version, tmp.trades, tmp.net_pnl);
            }
        }
    }
    if (rp) PQclear(rp);

    PGresult *rk = PQexec(conn, "SELECT id, topic, asset, title, content, array_to_string(tags, ','), importance FROM knowledge ORDER BY importance DESC, id LIMIT 64");
    if (rk && PQresultStatus(rk) == PGRES_TUPLES_OK) {
        int rows = PQntuples(rk);
        int out = 0;
        for (int i = 0; i < rows && out < max_knowledge; i++) {
            KnowledgeItem *k = &knowledge[out];
            memset(k, 0, sizeof(*k));
            k->id = atoi(PQgetvalue(rk, i, 0));
            snprintf(k->topic, sizeof(k->topic), "%s", PQgetvalue(rk, i, 1));
            snprintf(k->asset, sizeof(k->asset), "%s", PQgetvalue(rk, i, 2));
            snprintf(k->title, sizeof(k->title), "%s", PQgetvalue(rk, i, 3));
            snprintf(k->content, sizeof(k->content), "%s", PQgetvalue(rk, i, 4));
            snprintf(k->tags, sizeof(k->tags), "%s", PQgetvalue(rk, i, 5));
            k->importance = atof(PQgetvalue(rk, i, 6));
            out++;
        }
        if (out > 0) *n_knowledge = out;
    }
    if (rk) PQclear(rk);
    PQfinish(conn);
    return 0;
}
