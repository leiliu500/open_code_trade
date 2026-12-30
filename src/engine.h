#ifndef KESTREL_ENGINE_H
#define KESTREL_ENGINE_H

#include "types.h"

#define FEED_KRAKEN 0
#define FEED_STOCKS 1
#define FEED_OPTIONS 2
#define FEED_REST 3

void engine_init(Engine *G, Config *cfg);
void engine_start(Engine *G);
void engine_shutdown(Engine *G);

void engine_ingest_tick(Engine *G, int asset, const Tick *tick, uint64_t recv_ns, int source);
void engine_ingest_option_quote(Engine *G, const char *symbol, double bid, double ask,
                                double last, double delta, double gamma, double theta,
                                double iv, uint64_t recv_ns, int source);
void engine_update_market_clock(Engine *G, int is_open, uint64_t next_open_ns,
                                uint64_t next_close_ns, const char *status);
void engine_update_account(Engine *G, double equity, double buying_power,
                           double options_bp, const char *status, int ok);
void engine_set_option_contract(Engine *G, int asset, int slot, const OptionContract *c);
void engine_clear_option_contracts(Engine *G, int asset);
int engine_option_symbols(Engine *G, char symbols[][40], int max_symbols);
void engine_alert(Engine *G, const char *severity, const char *source, const char *title, const char *fmt, ...);

int engine_register_feed(Engine *G, const char *name, const char *url);
void engine_feed_set_connected(Engine *G, int idx, int connected, const char *subs);
void engine_feed_set_error(Engine *G, int idx, const char *err, int is_reconnect);
void engine_feed_note_msg(Engine *G, int idx);

double engine_crypto_trail_stop(int side, double entry, double best, double trail_bps,
                                double rt_cost, int *armed);
double engine_crypto_position_unrealized_locked(Engine *G, int asset);
double engine_crypto_unrealized_locked(Engine *G);
double engine_options_unrealized_locked(Engine *G);
double engine_crypto_equity_locked(Engine *G);
void engine_refresh_unrealized_locked(Engine *G);
void engine_risk_update_locked(Engine *G, uint64_t now);

/* AI applies guarded parameter updates (engine.c) */
int engine_apply_threshold_delta_locked(Engine *G, int asset, double delta, const char *note);
int engine_apply_weight_deltas_locked(Engine *G, int asset, const double deltas[COMP_COUNT], const char *note);
void engine_apply_risk_multiplier_locked(Engine *G, double target, const char *note);
void engine_ai_log_reflection(Engine *G, const Reflection *r, const char *trigger,
                              const char *prompt_summary, const char *response_json, const char *error);
void engine_periodic(Engine *G);

/* Auto-tune / validation controller (called with engine lock held unless noted) */
typedef struct {
    int trades, wins;
    double net, gross_bps, fee_bps, net_bps, win_sum, loss_sum;
    int asset_trades[3], asset_wins[3];
    double asset_net[3], asset_net_bps[3], asset_gross_bps[3], asset_fee_bps[3];
} TuneMetrics;

void engine_tune_metrics_locked(Engine *G, TuneMetrics *out);
int engine_tune_apply_locked(Engine *G);
void engine_tune_stop_locked(Engine *G);
void engine_tune_set_ai_locked(Engine *G, int enabled);
void engine_alert_locked(Engine *G, const char *severity, const char *source, const char *title, const char *fmt, ...);

#endif
