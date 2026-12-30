#include "ai.h"
#include "engine.h"
#include "agents.h"
#include "db.h"
#include "json.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pthread.h>
#include <time.h>

static pthread_mutex_t ai_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ai_cv = PTHREAD_COND_INITIALIZER;
static int ai_pending[2] = {0, 0};
static char ai_trigger[2][24] = {"", ""};
static int ai_stop_flag = 0;
static int ai_started = 0;
static pthread_t ai_thread;
static Engine *ai_engine = NULL;

/* ------------------------------------------------------------------ */
/* Prompt context                                                      */
/* ------------------------------------------------------------------ */

static void append_asset_context(Engine *G, StrBuf *sb, int a) {
    AssetInfo *ai = &G->assets[a];
    StrategyState *st = &G->states[a];
    Policy *p = &G->policies[a];
    Position *pos = &G->positions[a];
    sb_printf(sb,
              "  {\"asset\":\"%s\",\"strategy\":\"%s\",\"score\":%.4f,\"threshold\":%.4f,\"effective_threshold\":%.4f,"
              "\"edge_bps\":%.2f,\"cost_bps\":%.2f,\"option_edge_bps\":%.2f,\"option_cost_bps\":%.2f,"
              "\"regime\":\"%s\",\"price\":%.4f,\"spread_bps\":%.2f,\"vol_bps\":%.2f,\"block_reason\":\"%s\","
              "\"weights\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f],\"trades\":%ld,\"wins\":%ld,\"losses\":%ld,"
              "\"net_pnl\":%.2f,\"ema_expectancy_pct\":%.3f,\"arm\":%d,\"position\":\"%s\",\"position_qty\":%.4f,"
              "\"position_entry\":%.4f,\"ai_influenced\":%d}%s\n",
              asset_key_name(a), p->strategy_name, st->last_score, p->threshold, st->last_eff_threshold,
              st->last_edge_bps, st->last_cost_bps, st->last_option_edge_bps, st->last_option_cost_bps,
              st->regime_name, ai->mark, st->spread_bps, st->vol_bps,
              st->block_reason, p->w[0], p->w[1], p->w[2], p->w[3], p->w[4], p->w[5],
              p->trades, p->wins, p->losses, p->net_pnl, p->ema_expectancy, p->arm,
              pos->status == POS_FLAT ? "flat" : (pos->status == POS_OPEN ? "open" : "pending"),
              pos->status == POS_FLAT ? 0.0 : pos->qty, pos->entry_price, p->ai_influenced,
              a < ASSET_COUNT - 1 ? "," : "");
}

static void append_trade_history(Engine *G, StrBuf *sb, int max_n) {
    sb_append(sb, "  [");
    int emitted = 0;
    for (int k = 0; k < G->trade_count && emitted < max_n; k++) {
        int idx = (G->trade_head - 1 - k + TRADES_MAX * 2) % TRADES_MAX;
        TradeRecord *t = &G->trades[idx];
        if (G->tune_active && t->exit_ns < G->tune_started_ns) continue;
        sb_printf(sb,
                  "%s{\"asset\":\"%s\",\"side\":\"%s\",\"qty\":%.6g,\"entry\":%.6g,\"exit\":%.6g,"
                  "\"net_pnl\":%.2f,\"fees\":%.2f,\"return_pct\":%.2f,\"reason\":\"%s\",\"probe\":%s,\"hold_ms\":%llu,"
                  "\"entry_score\":%.3f,\"exit_score\":%.3f,\"regime\":%d,\"option\":\"%s\"}",
                  emitted ? "," : "", t->asset_name, t->side > 0 ? "LONG" : "SHORT", t->qty,
                  t->entry_price, t->exit_price, t->pnl_net, t->fees, t->return_pct,
                  t->exit_reason, t->probe ? "true" : "false", (unsigned long long)t->hold_ms,
                  t->entry_score, t->exit_score, t->regime, t->option_symbol);
        emitted++;
    }
    sb_append(sb, "]\n");
}

static void build_prompt(Engine *G, int is_risk, StrBuf *prompt, StrBuf *summary_out) {
    uint64_t now = now_ns();
    if (summary_out) sb_init(summary_out);
    sb_init(prompt);
    if (!is_risk) {
        sb_append(prompt,
            "You are the AI Strategist agent in KESTREL, a real-time crypto perpetuals and US options paper-trading system. "
            "Your model (DeepSeek V4.1 Flash) reviews performance and proposes BOUNDED, cost-aware refinements to deterministic "
            "indicators/policies. The deterministic edge gate never lets entries proceed unless expected move exceeds round-trip fees+slippage+spread, "
            "and thresholds are decaying probes toward that cost floor. Crypto trades are in-memory paper fills against live Kraken derivatives data. "
            "Options use Alpaca paper execution (indicative feed, no OPRA). Never invent data; use only the snapshot below.\n"
            "Objective: positive net-of-cost expectancy, enough trades to learn, controlled drawdown. Avoid disabling trading: small bounded threshold/weight changes only.\n"
            "Return ONLY a single JSON object (no markdown, no prose) with this schema:\n"
            "{\"summary\":\"<=600 chars diagnosis and plan\",\"threshold_deltas\":{\"BTC\":d,\"ETH\":d,\"SOL\":d,\"SPY\":d,\"QQQ\":d},"
            "\"weight_deltas\":{\"BTC\":[d0,d1,d2,d3,d4,d5],\"ETH\":[...],\"SOL\":[...],\"SPY\":[...],\"QQQ\":[...]},"
            "\"memory\":[\"<=3 concise lessons for future you\"],\"alerts\":[{\"severity\":\"info|warning\",\"message\":\"...\"}],\"confidence\":0.0}\n"
            "Rules: threshold delta magnitude <= 0.03; weight delta magnitude <= 0.15; all changes are clamped by guardrails; include only assets you want to change; "
            "prefer no change when evidence is thin. The 6 weights correspond to the composite components documented in knowledge. "
            "If a strategy trades too rarely, lower its threshold slightly within bounds; if it churns or loses after costs, raise threshold or reweight toward components with better realized outcomes or current regime fit.\n");
    } else {
        sb_append(prompt,
            "You are the AI Risk Critic agent in KESTREL, a real-time crypto perpetuals and US options paper-trading system. "
            "Review portfolio risk, exposure, drawdown, volatility regime, halt state and recent trades. Propose a bounded risk multiplier "
            "for new position sizing only. Deterministic circuit breakers remain sovereign. Do not disable all trading unless conditions are clearly dangerous; "
            "small calibration is preferred. Crypto is an in-memory paper ledger against live Kraken derivatives; options execute on Alpaca paper (indicative feed).\n"
            "Return ONLY a single JSON object (no markdown, no prose) with this schema:\n"
            "{\"summary\":\"<=600 chars risk diagnosis\",\"risk_multiplier\":0.4_to_1.5,\"memory\":[\"<=3 concise risk lessons\"],"
            "\"alerts\":[{\"severity\":\"info|warning\",\"message\":\"...\"}],\"confidence\":0.0}\n"
            "Rules: risk_multiplier is clamped to [0.40,1.50]; lower it for elevated volatility, losses, exposure concentration or drawdown; raise modestly only when equity is stable and volatility is calm. "
            "You cannot change halt flags or limits.\n");
    }

    pthread_mutex_lock(&G->mu);
    engine_refresh_unrealized_locked(G);
    double c_exp = 0, o_exp = 0;
    for (int a = 0; a < 3; a++) if (G->positions[a].status == POS_OPEN) c_exp += fabs(G->positions[a].qty * (G->assets[a].mark > 0 ? G->assets[a].mark : G->positions[a].entry_price));
    for (int a = 3; a < 5; a++) if (G->positions[a].status == POS_OPEN) o_exp += fabs(G->positions[a].notional);
    sb_printf(prompt,
        "\n=== LIVE SNAPSHOT (UTC %llu) ===\n"
        "Portfolio: crypto_equity=%.2f (initial %.2f, realized=%.2f, unrealized=%.2f, fees=%.2f, peak=%.2f, exposure=%.2f); "
        "options_equity=%.2f (initial %.2f, realized=%.2f, unrealized=%.2f, fees=%.2f, peak=%.2f, exposure=%.2f); "
        "options_broker_equity=%.2f buying_power=%.2f; risk_multiplier=%.3f; market_open=%s (%s); halt=%s (%s); total_closed_trades=%llu; "
        "ai_model=%s; options_data=%s.\n",
        (unsigned long long)(now / 1000000000ULL),
        G->crypto_equity, G->crypto_initial, G->crypto_realized, engine_crypto_unrealized_locked(G), G->crypto_fees, G->crypto_peak, c_exp,
        G->options_equity, G->options_initial, G->options_realized, G->options_unrealized, G->options_fees, G->options_peak, o_exp,
        G->options_broker_equity, G->options_buying_power, G->risk_multiplier, G->market_open ? "true" : "false",
        G->market_status, G->halt_new_entries ? "true" : "false", G->halt_reason,
        (unsigned long long)G->trade_seq, G->ai_model, G->options_data_ok ? "ok" : "connecting");
    sb_append(prompt, "Assets:\n  [\n");
    /* assets comma formatting is emitted inside append_asset_context; wrap objects in array */
    for (int a = 0; a < ASSET_COUNT; a++) append_asset_context(G, prompt, a);
    sb_append(prompt, "  ]\nRecent closed trades (newest first):\n");
    append_trade_history(G, prompt, 12);

    sb_append(prompt, "Agent performance:\n");
    for (int i = 0; i < G->n_agents; i++) {
        Agent *ag = &G->agents[i];
        if (ag->kind == AGENT_AI) continue;
        sb_printf(prompt, "  %s: runs=%llu decisions=%llu trades=%ld wins=%ld losses=%ld net_pnl=%.2f fees=%.2f\n",
                  ag->name, (unsigned long long)ag->runs, (unsigned long long)ag->decisions,
                  ag->trades, ag->wins, ag->losses, ag->net_pnl, ag->fees);
    }
    char kctx[2048];
    int kn = agents_knowledge_context(G, is_risk ? ASSET_SPY : ASSET_BTC,
                                      is_risk ? "risk drawdown exposure cost gate circuit breaker" : "strategy cost-aware learning flow momentum threshold",
                                      kctx, sizeof(kctx));
    if (kn == 0) {
        strncat(kctx, "[knowledge base] Every entry must clear a cost-aware edge gate; inactivity relaxes thresholds toward a cost-floor probe; closed trades drive bounded gradient/UCB/regime learning.", sizeof(kctx) - strlen(kctx) - 1);
    }
    sb_printf(prompt, "Relevant knowledge:\n%.1400s\n", kctx);

    Agent *self = is_risk ? agent_ai_risk(G) : agent_ai_strategist(G);
    if (self && self->mem_count > 0) {
        sb_append(prompt, "Your recent memories:\n");
        int start = (self->mem_head - self->mem_count + AGENT_MEM_MAX * 2) % AGENT_MEM_MAX;
        for (int k = 0; k < self->mem_count && k < 5; k++) {
            MemEntry *m = &self->mem[(start + k) % AGENT_MEM_MAX];
            sb_printf(prompt, "  - %s\n", m->content);
        }
    }
    sb_append(prompt, "=== END SNAPSHOT ===\nRespond now with the JSON object only.");
    if (summary_out) {
        const char *tag = is_risk ? "RiskCritic" : "Strategist";
        char ts[40];
        format_ts_iso(now, ts, sizeof(ts));
        sb_printf(summary_out, "%s snapshot %s: crypto_eq=%.2f options_eq=%.2f trades=%llu risk_mult=%.2f market=%s",
                  tag, ts, G->crypto_equity, G->options_equity, (unsigned long long)G->trade_seq, G->risk_multiplier,
                  G->market_open ? "OPEN" : "CLOSED");
    }
    pthread_mutex_unlock(&G->mu);
}

/* ------------------------------------------------------------------ */
/* CLI runner                                                          */
/* ------------------------------------------------------------------ */

static int run_cli(Engine *G, const char *prompt, char *out, size_t out_cap,
                   char *err, size_t err_cap, uint64_t *latency_ms) {
    out[0] = '\0'; err[0] = '\0';
    const char *cli = G->ai_cli[0] ? G->ai_cli : NULL;
    const char *model = G->ai_model[0] ? G->ai_model : "opencode/deepseek-v4.1-flash-free";
    if (!cli || access(cli, X_OK) != 0) {
        snprintf(err, err_cap, "LLM CLI not executable: %s", cli ? cli : "(empty)");
        return -1;
    }
    int pfd[2];
    if (pipe(pfd) != 0) { snprintf(err, err_cap, "pipe failed: %s", strerror(errno)); return -1; }
    uint64_t t0 = mono_ns();
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        snprintf(err, err_cap, "fork failed: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        const char *tmp = getenv("TMPDIR");
        char wd[512];
        snprintf(wd, sizeof(wd), "%s/kestrel-ai", (tmp && *tmp) ? tmp : "/tmp");
        mkdir(wd, 0700);
        if (chdir(wd) != 0) chdir("/tmp");
        const char *args[9];
        args[0] = cli;
        args[1] = "run";
        args[2] = "--archived";
        args[3] = "-m";
        args[4] = model;
        args[5] = "--format";
        args[6] = "json";
        args[7] = prompt;
        args[8] = NULL;
        execv(cli, (char *const *)args);
        _exit(127);
    }
    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
    StrBuf raw;
    sb_init(&raw);
    uint64_t deadline = t0 + 55000000000ULL; /* 55s cap */
    int status = 0, exited = 0, timed_out = 0;
    while (1) {
        char buf[8192];
        ssize_t n;
        int eof = 0;
        while ((n = read(pfd[0], buf, sizeof(buf))) > 0) {
            if (raw.len < 700000) sb_appendn(&raw, buf, (size_t)n);
        }
        if (n == 0) eof = 1;
        else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) eof = 1;
        if (!exited) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = 1;
        }
        if (eof && exited) break;
        if (mono_ns() >= deadline) { timed_out = 1; break; }
        if (eof && !exited) { sleep_ms(20); continue; }
        struct pollfd p = { .fd = pfd[0], .events = POLLIN, .revents = 0 };
        poll(&p, 1, 80);
    }
    if (!exited) {
        if (timed_out) kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        exited = 1;
    }
    close(pfd[0]);
    *latency_ms = (mono_ns() - t0) / 1000000ULL;
    if (timed_out) {
        snprintf(err, err_cap, "LLM CLI timed out after 55s");
        sb_free(&raw);
        return -1;
    }

    /* Extract text from NDJSON events (type="text" -> part.text), concatenating multiple parts. */
    StrBuf text;
    sb_init(&text);
    if (raw.data && raw.len) {
        char *copy = malloc(raw.len + 1);
        if (copy) {
            memcpy(copy, raw.data, raw.len + 1);
            char *save = NULL;
            for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
                while (*line && isspace((unsigned char)*line)) line++;
                if (*line != '{') continue;
                char *lb = strdup(line);
                if (!lb) continue;
                JNode *nodes = malloc(sizeof(JNode) * 512);
                JDOM dom;
                if (nodes && jdom_parse_json(&dom, nodes, 512, lb, (int)strlen(lb)) == 0) {
                    const JNode *o = &dom.nodes[dom.root];
                    const JNode *typ = jget(&dom, o, "type");
                    char tbuf[24] = "";
                    if (typ) jstr_copy(typ, tbuf, sizeof(tbuf));
                    if (strcmp(tbuf, "text") == 0) {
                        const JNode *part = jget(&dom, o, "part");
                        const JNode *txt = part ? jget(&dom, part, "text") : NULL;
                        if (txt && txt->type == J_STR && txt->str_len > 0) sb_append(&text, txt->str ? txt->str : "");
                    }
                }
                free(nodes);
                free(lb);
            }
            free(copy);
        }
    }
    const char *chosen = NULL;
    if (text.len > 0) chosen = text.data;
    else if (raw.len > 0) chosen = raw.data;
    if (!chosen) {
        snprintf(err, err_cap, "empty LLM output (exit=%d)", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        sb_free(&raw); sb_free(&text);
        return -1;
    }
    /* Bounded copy into out */
    size_t cl = strlen(chosen);
    if (cl >= out_cap) cl = out_cap - 1;
    memcpy(out, chosen, cl);
    out[cl] = '\0';
    /* Strip ANSI escapes if any */
    char *w = out;
    for (char *r = out; *r; ) {
        if (*r == '\x1b' && r[1] == '[') {
            r += 2;
            while (*r && !(*r >= '@' && *r <= '~')) r++;
            if (*r) r++;
        } else *w++ = *r++;
    }
    *w = '\0';
    if (text.len == 0) {
        /* remove CLI header line if present ("> build ...") */
        char *nl = strchr(out, '\n');
        if (out[0] == '>' && nl) memmove(out, nl + 1, strlen(nl + 1) + 1);
    }
    sb_free(&raw);
    sb_free(&text);
    if (!out[0]) {
        snprintf(err, err_cap, "LLM returned no text");
        return -1;
    }
    return 0;
}

/* Extract the first balanced JSON object from text. Returns length or 0. */
static size_t extract_json_object(const char *text, char *out, size_t cap) {
    const char *s = strchr(text, '{');
    if (!s) return 0;
    int depth = 0, in_str = 0, esc = 0;
    const char *e = NULL;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if (in_str) {
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') in_str = 1;
        else if (c == '{') depth++;
        else if (c == '}') { depth--; if (depth == 0) { e = p; break; } }
    }
    if (!e) return 0;
    size_t len = (size_t)(e - s + 1);
    if (len >= cap) len = cap - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    return len;
}

/* ------------------------------------------------------------------ */
/* Reflection run + guarded application                                */
/* ------------------------------------------------------------------ */

typedef struct {
    char msg[200];
    int sev_warn;
} PendingAlert;

static int apply_reflection(Engine *G, int is_risk, const char *agent_name, const char *json_text,
                            char *applied_text, size_t acap, char *summary, size_t scap,
                            PendingAlert *alerts, int max_alerts, int *n_alerts) {
    size_t len = strlen(json_text);
    char *buf = malloc(len + 1);
    if (!buf) return 0;
    memcpy(buf, json_text, len + 1);
    JNode pool[1024];
    JDOM dom;
    if (jdom_parse_json(&dom, pool, 1024, buf, (int)len) != 0) { free(buf); return 0; }
    const JNode *root = &dom.nodes[dom.root];
    if (root->type != J_OBJ) { free(buf); return 0; }

    const JNode *sn = jget(&dom, root, "summary");
    if (sn && sn->type == J_STR) jstr_copy(sn, summary, scap);
    else snprintf(summary, scap, "(no summary)");

    size_t au = 0;
    applied_text[0] = '\0';
    int changed = 0;
    pthread_mutex_lock(&G->mu);
    if (!is_risk) {
        const JNode *td = jget(&dom, root, "threshold_deltas");
        if (td && td->type == J_OBJ) {
            for (int a = 0; a < ASSET_COUNT; a++) {
                const JNode *n = jget(&dom, td, asset_key_name(a));
                if (!n) continue;
                double d = jnum(n, 0.0);
                if (fabs(d) < 0.0005) continue;
                char note[120];
                snprintf(note, sizeof(note), "AI strategist review: %s", summary);
                if (engine_apply_threshold_delta_locked(G, a, d, note)) {
                    changed++;
                    au += (size_t)snprintf(applied_text + au, au < acap ? acap - au : 0, "%s%s threshold %+.3f",
                                           au ? "; " : "", asset_key_name(a), d);
                }
            }
        }
        const JNode *wd = jget(&dom, root, "weight_deltas");
        if (wd && wd->type == J_OBJ) {
            for (int a = 0; a < ASSET_COUNT; a++) {
                const JNode *arr = jget(&dom, wd, asset_key_name(a));
                if (!arr || arr->type != J_ARR) continue;
                double deltas[COMP_COUNT] = {0};
                int any = 0;
                for (int i = 0; i < COMP_COUNT; i++) {
                    const JNode *v = jidx(&dom, arr, i);
                    deltas[i] = v ? jnum(v, 0.0) : 0.0;
                    if (fabs(deltas[i]) > 0.0005) any = 1;
                }
                if (!any) continue;
                char note[120];
                snprintf(note, sizeof(note), "AI strategist review: %s", summary);
                if (engine_apply_weight_deltas_locked(G, a, deltas, note)) {
                    changed++;
                    if (au + 40 < acap) au += (size_t)snprintf(applied_text + au, acap - au, "%s%s weights", au ? "; " : "", asset_key_name(a));
                }
            }
        }
    } else {
        const JNode *rm = jget(&dom, root, "risk_multiplier");
        if (rm && rm->type == J_NUM) {
            double old = G->risk_multiplier;
            engine_apply_risk_multiplier_locked(G, rm->num, summary);
            if (fabs(G->risk_multiplier - old) >= 0.005) {
                changed++;
                au += (size_t)snprintf(applied_text + au, au < acap ? acap - au : 0, "risk_multiplier %.2f -> %.2f", old, G->risk_multiplier);
            }
        }
    }
    const JNode *mem = jget(&dom, root, "memory");
    Agent *self = is_risk ? agent_ai_risk(G) : agent_ai_strategist(G);
    if (mem && mem->type == J_ARR && self) {
        int lim = jlen(mem) < 3 ? jlen(mem) : 3;
        for (int i = 0; i < lim; i++) {
            const JNode *m = jidx(&dom, mem, i);
            if (m && m->type == J_STR) {
                char mbuf[220];
                jstr_copy(m, mbuf, sizeof(mbuf));
                if (mbuf[0]) agent_memory_push(G, self, "reflection-lesson", mbuf, 0.8);
            }
        }
    }
    const JNode *al = jget(&dom, root, "alerts");
    if (al && al->type == J_ARR) {
        int lim = jlen(al) < max_alerts ? jlen(al) : max_alerts;
        for (int i = 0; i < lim; i++) {
            const JNode *a = jidx(&dom, al, i);
            if (!a || a->type != J_OBJ) continue;
            char sev[16], msg[200];
            const JNode *sn2 = jget(&dom, a, "severity");
            if (sn2 && sn2->type == J_STR) jstr_copy(sn2, sev, sizeof(sev)); else snprintf(sev, sizeof(sev), "info");
            const JNode *mn = jget(&dom, a, "message");
            if (mn && mn->type == J_STR) jstr_copy(mn, msg, sizeof(msg)); else continue;
            if (!msg[0]) continue;
            PendingAlert *pa = &alerts[(*n_alerts)++];
            snprintf(pa->msg, sizeof(pa->msg), "%s", msg);
            pa->sev_warn = (strcasecmp(sev, "warning") == 0 || strcasecmp(sev, "error") == 0);
        }
    }
    (void)agent_name;
    pthread_mutex_unlock(&G->mu);
    if (!applied_text[0]) snprintf(applied_text, acap, "no parameter changes");
    free(buf);
    return changed;
}

static void run_reflection(Engine *G, int is_risk, const char *trigger) {
    Agent *self = is_risk ? agent_ai_risk(G) : agent_ai_strategist(G);
    const char *agent_name = self ? self->name : (is_risk ? "ai-DEEPSEEK-RISK" : "ai-DEEPSEEK-STRATEGIST");
    pthread_mutex_lock(&G->mu);
    G->ai_busy = 1;
    snprintf(G->ai_status, sizeof(G->ai_status), "%s reflecting (%s)...", is_risk ? "Risk Critic" : "Strategist", trigger);
    if (self) snprintf(self->status, sizeof(self->status), "THINKING");
    pthread_mutex_unlock(&G->mu);
    LOGI("AI %s reflection started (%s)", agent_name, trigger);

    StrBuf prompt, psummary;
    build_prompt(G, is_risk, &prompt, &psummary);

    char *out = calloc(1, 65536);
    char err[256] = "";
    char jsonbuf[32768] = "";
    uint64_t latency_ms = 0;
    int rc = out ? run_cli(G, prompt.data ? prompt.data : "", out, 65536, err, sizeof(err), &latency_ms) : -1;
    if (rc != 0) LOGW("AI CLI failed: %s (latency=%llums)", err, (unsigned long long)latency_ms);
    size_t jl = (rc == 0) ? extract_json_object(out, jsonbuf, sizeof(jsonbuf)) : 0;

    Reflection r;
    memset(&r, 0, sizeof(r));
    r.ts_ns = now_ns();
    r.ok = (jl > 0) ? 1 : 0;
    snprintf(r.agent, sizeof(r.agent), "%s", agent_name);
    snprintf(r.trigger, sizeof(r.trigger), "%s", trigger ? trigger : "scheduled");
    snprintf(r.model, sizeof(r.model), "%s", G->ai_model);
    r.latency_ms = latency_ms;

    StrBuf resp_json;
    sb_init(&resp_json);
    if (jl > 0) {
        char applied_text[256] = "", summary[512] = "";
        PendingAlert alerts[3];
        int n_alerts = 0;
        int changed = apply_reflection(G, is_risk, agent_name, jsonbuf, applied_text, sizeof(applied_text),
                                       summary, sizeof(summary), alerts, 3, &n_alerts);
        r.applied = changed > 0 ? 1 : 0;
        snprintf(r.summary, sizeof(r.summary), "%s", summary[0] ? summary : "(no summary)");
        snprintf(r.applied_text, sizeof(r.applied_text), "%s", applied_text);
        sb_append(&resp_json, jsonbuf);
        /* alerts emitted outside engine lock */
        for (int i = 0; i < n_alerts; i++) {
            engine_alert(G, alerts[i].sev_warn ? "warning" : "info", agent_name,
                         is_risk ? "AI Risk Critic advisory" : "AI Strategist advisory", "%s", alerts[i].msg);
        }
    } else {
        r.applied = 0;
        snprintf(r.summary, sizeof(r.summary), "AI reflection failed: %s", rc != 0 ? err : "response was not valid JSON");
        if (rc == 0 && out && out[0]) {
            /* response wasn't valid JSON: preserve it wrapped as valid JSON */
            sb_append(&resp_json, "{\"parse_error\":\"model did not return a single valid JSON object\",\"raw\":");
            sb_append_json_str(&resp_json, out);
            sb_append(&resp_json, "}");
        } else {
            sb_append(&resp_json, "{\"error\":");
            sb_append_json_str(&resp_json, err);
            sb_append(&resp_json, "}");
        }
    }

    /* engine_ai_log_reflection inserts into ring + DB; call unlocked. */
    engine_ai_log_reflection(G, &r, trigger, psummary.data ? psummary.data : "", resp_json.data ? resp_json.data : "{}", r.ok ? NULL : err);
    sb_free(&resp_json);

    pthread_mutex_lock(&G->mu);
    G->ai_busy = 0;
    G->ai_runs++;
    if (r.ok) { G->ai_ok++; G->ai_last_ok_ns = now_ns(); } else G->ai_errors++;
    if (is_risk) G->ai_last_risk_ns = now_ns(); else G->ai_last_strategist_ns = now_ns();
    snprintf(G->ai_status, sizeof(G->ai_status), "%s", r.ok ? (r.applied ? "applied bounded changes; idle" : "review complete (no changes); idle") : "last reflection failed; idle");
    if (self) {
        self->runs++;
        self->last_run_ns = now_ns();
        self->last_latency_us = (double)latency_ms * 1000.0;
        self->avg_latency_us = self->avg_latency_us <= 0 ? self->last_latency_us : self->avg_latency_us * 0.8 + self->last_latency_us * 0.2;
        if (r.ok) self->proposals++;
        snprintf(self->status, sizeof(self->status), "IDLE");
        snprintf(self->last_summary, sizeof(self->last_summary), "%s", r.summary);
    }
    pthread_mutex_unlock(&G->mu);
    db_save_agent_run(agent_name, "reflection", r.ok ? (r.applied ? "applied" : "ok") : "error",
                      latency_ms * 1000ULL, r.summary, "{}");
    db_save_agent_perf(self);
    LOGI("AI %s reflection done ok=%d applied=%d latency=%llums: %.160s", agent_name, r.ok, r.applied,
         (unsigned long long)latency_ms, r.summary);
    sb_free(&prompt);
    sb_free(&psummary);
    free(out);
}

/* ------------------------------------------------------------------ */
/* Scheduler thread                                                    */
/* ------------------------------------------------------------------ */

static void *ai_thread_fn(void *arg) {
    Engine *G = (Engine *)arg;
    uint64_t next_strat = mono_ns() + 30000000000ULL;
    uint64_t next_risk = mono_ns() + 50000000000ULL;
    for (;;) {
        uint64_t nowm = mono_ns();
        pthread_mutex_lock(&ai_mu);
        if (!ai_stop_flag && G->ai_enabled) {
            if (!ai_pending[0] && nowm >= next_strat) {
                ai_pending[0] = 1;
                snprintf(ai_trigger[0], sizeof(ai_trigger[0]), "scheduled");
            }
            if (!ai_pending[1] && nowm >= next_risk) {
                ai_pending[1] = 1;
                snprintf(ai_trigger[1], sizeof(ai_trigger[1]), "scheduled");
            }
        }
        if (!ai_stop_flag && !ai_pending[0] && !ai_pending[1]) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;
            pthread_cond_timedwait(&ai_cv, &ai_mu, &ts);
        }
        if (ai_stop_flag) { pthread_mutex_unlock(&ai_mu); break; }
        int do_risk = 0, do_strat = 0;
        char trig[24] = "";
        if (ai_pending[0]) { do_strat = 1; ai_pending[0] = 0; snprintf(trig, sizeof(trig), "%s", ai_trigger[0][0] ? ai_trigger[0] : "manual"); ai_trigger[0][0] = '\0'; }
        else if (ai_pending[1]) { do_risk = 1; ai_pending[1] = 0; snprintf(trig, sizeof(trig), "%s", ai_trigger[1][0] ? ai_trigger[1] : "manual"); ai_trigger[1][0] = '\0'; }
        pthread_mutex_unlock(&ai_mu);
        if (do_strat || do_risk) {
            run_reflection(G, do_risk, trig);
            uint64_t done = mono_ns();
            if (do_strat) next_strat = done + (uint64_t)(G->cfg->ai_reflect_interval_sec > 15 ? G->cfg->ai_reflect_interval_sec : 15) * 1000000000ULL;
            else next_risk = done + (uint64_t)(G->cfg->ai_risk_interval_sec > 15 ? G->cfg->ai_risk_interval_sec : 15) * 1000000000ULL;
        }
    }
    return NULL;
}

void ai_start(Engine *G) {
    if (ai_started) return;
    ai_engine = G;
    ai_stop_flag = 0;
    ai_pending[0] = ai_pending[1] = 0;
    if (pthread_create(&ai_thread, NULL, ai_thread_fn, G) == 0) ai_started = 1;
}

void ai_stop(void) {
    if (!ai_started) return;
    pthread_mutex_lock(&ai_mu);
    ai_stop_flag = 1;
    pthread_cond_broadcast(&ai_cv);
    pthread_mutex_unlock(&ai_mu);
    pthread_join(ai_thread, NULL);
    ai_started = 0;
}

int ai_request_reflection(Engine *G, const char *agent_name, const char *trigger) {
    (void)G;
    if (!ai_started) return -1;
    int which = -1;
    if (agent_name && strstr(agent_name, "RISK")) which = 1;
    else if (agent_name && strstr(agent_name, "STRATEG")) which = 0;
    if (which < 0) return -1;
    pthread_mutex_lock(&ai_mu);
    ai_pending[which] = 1;
    snprintf(ai_trigger[which], sizeof(ai_trigger[which]), "%s", trigger ? trigger : "manual");
    pthread_cond_broadcast(&ai_cv);
    pthread_mutex_unlock(&ai_mu);
    return 0;
}
