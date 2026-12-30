#include "config.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#define MAX_KV 160
typedef struct { char key[64]; char val[768]; } KV;

static KV g_kv[MAX_KV];
static int g_nkv = 0;
static Config g_cfg;
static int g_loaded = 0;

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static void kv_set(const char *key, const char *val) {
    for (int i = 0; i < g_nkv; i++) {
        if (strcmp(g_kv[i].key, key) == 0) {
            snprintf(g_kv[i].val, sizeof(g_kv[i].val), "%s", val);
            return;
        }
    }
    if (g_nkv < MAX_KV) {
        snprintf(g_kv[g_nkv].key, sizeof(g_kv[g_nkv].key), "%s", key);
        snprintf(g_kv[g_nkv].val, sizeof(g_kv[g_nkv].val), "%s", val);
        g_nkv++;
    }
}

const char *cfg_get(const char *key, const char *def) {
    const char *env = getenv(key);
    if (env && *env) return env;
    for (int i = 0; i < g_nkv; i++) {
        if (strcmp(g_kv[i].key, key) == 0) return g_kv[i].val;
    }
    return def;
}

static int cfg_int(const char *key, int def) {
    const char *v = cfg_get(key, NULL);
    if (!v || !*v) return def;
    return atoi(v);
}

static double cfg_double(const char *key, double def) {
    const char *v = cfg_get(key, NULL);
    if (!v || !*v) return def;
    return atof(v);
}

static void cfg_str(const char *key, const char *def, char *out, size_t n) {
    const char *v = cfg_get(key, def);
    snprintf(out, n, "%s", v ? v : def);
}

int config_load(const char *path) {
    FILE *f = path ? fopen(path, "r") : NULL;
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f)) {
            char *s = trim(line);
            if (*s == '\0' || *s == '#') continue;
            if (strncmp(s, "export ", 7) == 0) s = trim(s + 7);
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = '\0';
            char *k = trim(s);
            char *v = trim(eq + 1);
            size_t vl = strlen(v);
            if (vl >= 2 && ((v[0] == '"' && v[vl-1] == '"') || (v[0] == '\'' && v[vl-1] == '\''))) {
                v[vl-1] = '\0';
                v++;
            }
            kv_set(k, v);
        }
        fclose(f);
    }

    memset(&g_cfg, 0, sizeof(g_cfg));
    cfg_str("APP_NAME", "KESTREL", g_cfg.app_name, sizeof(g_cfg.app_name));
    cfg_str("DASHBOARD_BIND", "127.0.0.1", g_cfg.bind_addr, sizeof(g_cfg.bind_addr));
    g_cfg.port = cfg_int("DASHBOARD_PORT", 8787);
    cfg_str("DATABASE_URL", "postgresql://leiliu@127.0.0.1:55432/open_code_trade", g_cfg.database_url, sizeof(g_cfg.database_url));
    cfg_str("TRADING_MODE", "paper", g_cfg.trading_mode, sizeof(g_cfg.trading_mode));
    cfg_str("OPTIONS_EXECUTION", "alpaca", g_cfg.options_execution, sizeof(g_cfg.options_execution));
    g_cfg.crypto_initial_equity = cfg_double("CRYPTO_INITIAL_EQUITY", 100000.0);
    g_cfg.options_initial_equity = cfg_double("OPTIONS_INITIAL_EQUITY", 100000.0);

    cfg_str("KRAKEN_WS_URL", "wss://uws.kraken.com/v2/public", g_cfg.kraken_ws, sizeof(g_cfg.kraken_ws));
    cfg_str("KRAKEN_SYMBOL_BTC", "PF_XBTUSD", g_cfg.kraken_sym_btc, sizeof(g_cfg.kraken_sym_btc));
    cfg_str("KRAKEN_SYMBOL_ETH", "PF_ETHUSD", g_cfg.kraken_sym_eth, sizeof(g_cfg.kraken_sym_eth));
    cfg_str("KRAKEN_SYMBOL_SOL", "PF_SOLUSD", g_cfg.kraken_sym_sol, sizeof(g_cfg.kraken_sym_sol));
    g_cfg.crypto_fee_bps = cfg_double("CRYPTO_FEE_BPS", 5.0);
    g_cfg.crypto_slippage_bps = cfg_double("CRYPTO_SLIPPAGE_BPS", 0.5);

    cfg_str("ALPACA_KEY_ID", "", g_cfg.alpaca_key, sizeof(g_cfg.alpaca_key));
    cfg_str("ALPACA_SECRET_KEY", "", g_cfg.alpaca_secret, sizeof(g_cfg.alpaca_secret));
    cfg_str("ALPACA_BASE_URL", "https://paper-api.alpaca.markets", g_cfg.alpaca_base, sizeof(g_cfg.alpaca_base));
    cfg_str("ALPACA_DATA_WS_URL", "wss://stream.data.alpaca.markets/v2/iex", g_cfg.alpaca_data_ws, sizeof(g_cfg.alpaca_data_ws));
    cfg_str("ALPACA_OPTIONS_WS_URL", "wss://stream.data.alpaca.markets/v1beta1/indicative", g_cfg.alpaca_options_ws, sizeof(g_cfg.alpaca_options_ws));
    cfg_str("ALPACA_OPTIONS_FEED", "indicative", g_cfg.alpaca_options_feed, sizeof(g_cfg.alpaca_options_feed));

    g_cfg.option_fee_per_contract = cfg_double("OPTION_FEE_PER_CONTRACT", 0.65);
    g_cfg.option_slippage_per_contract = cfg_double("OPTION_SLIPPAGE_PER_CONTRACT", 0.01);
    g_cfg.option_target_dte = cfg_int("OPTION_TARGET_DTE", 4);
    g_cfg.option_chain_refresh_sec = cfg_int("OPTION_CHAIN_REFRESH_SEC", 90);

    cfg_str("LLM_MODEL", "opencode/deepseek-v4.1-flash-free", g_cfg.llm_model, sizeof(g_cfg.llm_model));
    cfg_str("LLM_CLI", "", g_cfg.llm_cli, sizeof(g_cfg.llm_cli));
    g_cfg.ai_reflect_interval_sec = cfg_int("AI_REFLECT_INTERVAL_SEC", 180);
    g_cfg.ai_risk_interval_sec = cfg_int("AI_RISK_INTERVAL_SEC", 420);
    g_cfg.ai_enabled = cfg_int("AI_ENABLED", 1);

    g_cfg.risk_crypto_max_exposure = cfg_double("RISK_CRYPTO_MAX_EXPOSURE", 0.30);
    g_cfg.risk_options_max_premium = cfg_double("RISK_OPTIONS_MAX_PREMIUM", 0.06);
    g_cfg.risk_daily_loss_limit = cfg_double("RISK_DAILY_LOSS_LIMIT", 0.04);
    g_cfg.risk_max_drawdown = cfg_double("RISK_MAX_DRAWDOWN", 0.10);
    g_cfg.risk_max_contracts = cfg_int("RISK_MAX_CONTRACTS_PER_POS", 2);
    g_loaded = 1;
    return 0;
}

Config *config_get(void) {
    if (!g_loaded) config_load(".env");
    return &g_cfg;
}
