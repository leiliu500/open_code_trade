#ifndef KESTREL_CONFIG_H
#define KESTREL_CONFIG_H

#include <stddef.h>

typedef struct {
    char app_name[32];
    char bind_addr[64];
    int port;
    char database_url[256];
    char trading_mode[16];
    char options_execution[16];
    double crypto_initial_equity;
    double options_initial_equity;

    char kraken_ws[192];
    char kraken_sym_btc[32];
    char kraken_sym_eth[32];
    char kraken_sym_sol[32];
    double crypto_fee_bps;
    double crypto_slippage_bps;

    char alpaca_key[160];
    char alpaca_secret[160];
    char alpaca_base[192];
    char alpaca_data_ws[192];
    char alpaca_options_ws[192];
    char alpaca_options_feed[32];

    double option_fee_per_contract;
    double option_slippage_per_contract;
    int option_target_dte;
    int option_chain_refresh_sec;

    char llm_model[128];
    char llm_cli[512];
    int ai_reflect_interval_sec;
    int ai_risk_interval_sec;
    int ai_enabled;

    double risk_crypto_max_exposure;
    double risk_options_max_premium;
    double risk_daily_loss_limit;
    double risk_max_drawdown;
    int risk_max_contracts;
} Config;

Config *config_get(void);
const char *cfg_get(const char *key, const char *def);
int config_load(const char *path);

#endif
