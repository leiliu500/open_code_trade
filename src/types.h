#ifndef KESTREL_TYPES_H
#define KESTREL_TYPES_H

#include <stdint.h>
#include <pthread.h>
#include <stddef.h>
#include "config.h"

#define KESTREL_VERSION "2.0.0"
#define ASSET_COUNT 5
#define AGENT_COUNT_MAX 12
#define KNOWLEDGE_MAX 64
#define TRADES_MAX 1024
#define SIGNALS_MAX 512
#define ALERTS_MAX 96
#define EQUITY_HIST_MAX 900
#define REFLECTIONS_MAX 16
#define FEEDS_MAX 8
#define AGENT_MEM_MAX 24
#define COMP_COUNT 6
#define OPTION_SLOTS 2
#define STRATEGY_COUNT 5

typedef enum {
    ASSET_BTC = 0,
    ASSET_ETH = 1,
    ASSET_SOL = 2,
    ASSET_SPY = 3,
    ASSET_QQQ = 4
} AssetId;

typedef enum {
    ACT_HOLD = 0,
    ACT_LONG = 1,
    ACT_SHORT = 2
} Action;

typedef enum {
    POS_FLAT = 0,
    POS_PENDING_ENTRY = 1,
    POS_OPEN = 2,
    POS_PENDING_EXIT = 3
} PosStatus;

typedef enum {
    REGIME_CALM = 0,
    REGIME_TREND_UP = 1,
    REGIME_TREND_DOWN = 2,
    REGIME_VOLATILE = 3
} Regime;

typedef enum {
    AGENT_DET = 0,
    AGENT_AI = 1
} AgentKind;

typedef struct {
    double bid, ask, last, mark;
    double bid_qty, ask_qty;
    double volume;
    double funding;
    uint64_t ts_ns;
    int has_bid_ask;
    int source; /* 0 ws, 1 rest */
} Tick;

typedef struct {
    char name[8];
    char venue[48];
    int is_option;
    char stream_symbol[48];
    char indicator_name[64];
    char indicator_short[24];
    char indicator_desc[256];
    char comp_labels[COMP_COUNT][24];

    /* market state */
    double bid, ask, last, mark, prev_mark;
    double bid_qty, ask_qty, volume, funding;
    uint64_t last_tick_ns, last_mark_ns;
    uint64_t tick_count;
    int has_market;
    double latency_ema_us, latency_max_us;
    uint64_t decisions;
    double session_high, session_low;
} AssetInfo;

typedef struct {
    double threshold;
    double threshold_min, threshold_max, threshold_initial;
    double probe_floor;
    double exit_threshold;
    double w[COMP_COUNT];
    double expected_move_bps;
    double cost_mult;

    /* crypto stop/target in bps */
    double sl_atr, tp_atr, trail_atr;
    double min_stop_bps, min_tp_bps;
    double max_hold_s, cooldown_s, probe_after_s, min_hold_s;
    double base_notional;
    double tau_fast, tau_med, tau_slow;

    /* options policy */
    double opt_tp_pct, opt_sl_pct, opt_trail_pct, opt_max_hold_s;
    int max_contracts;

    /* statistics + learning */
    long trades, wins, losses;
    double gross_pnl, net_pnl, fees_paid;
    double ema_expectancy;
    double last_trade_ns;
    double last_update_ns;
    uint64_t arm_pulls[3];
    double arm_reward[3];
    double arm_reward_sq[3];
    int arm;
    double regime_adj[4];
    int version;
    int ai_influenced;
    char last_ai_note[192];
    char strategy_name[32];
    char indicator_short[24];
} Policy;

typedef struct {
    int initialized;
    uint64_t last_tick_ns;
    uint64_t updates;
    double dt;
    double base_vol;

    double prev_mid, prev_volume;
    double ema_short, ema_fast, ema_med, ema_slow;
    double prev_ema_fast;
    double vwap;
    double var_short, var_slow;
    double vol_bps, vol_slow_bps;
    double flow_ema, micro_ema_dev, intensity_ema, ema_volume;
    double shock_ema, slope_prev, accel_ema;
    double hist[512];
    int hist_n, hist_pos;
    double spread_bps;

    double z_fast, z_med, z_slow, flow_n, micro_n, carry_n;
    double compression, vol_ratio, expansion, range_pos, exhaustion, accel_n, shock_n;
    double stop_bps, tp_bps, trail_bps, risk_unit_bps;
    double strength; /* 0..1 composite momentum strength */

    double comps[COMP_COUNT];
    double features[8];
    double last_score, last_edge_bps, last_cost_bps, last_threshold, last_eff_threshold;
    double last_raw;
    double last_option_edge_bps, last_option_cost_bps, last_option_spot;
    int regime;
    int last_action;
    char regime_name[16];
    char block_reason[80];
    uint64_t last_signal_ns;
} StrategyState;

typedef struct {
    int valid;
    char symbol[40];
    char underlying[8];
    char type; /* 'C' or 'P' */
    double strike;
    char expiry[16];
    int dte;
    double bid, ask, last, mid;
    double delta, gamma, theta, vega, iv;
    double open_interest;
    double spread_pct;
    uint64_t quote_ts_ns;
    int quote_source; /* 0 none, 1 ws, 2 rest */
    int quote_count;
} OptionContract;

typedef struct {
    PosStatus status;
    int side; /* +1 long, -1 short; options are always +1 (long premium) */
    double qty;
    double entry_price, mark_price;
    double stop_price, target_price, trail_price, best_price;
    double notional;
    double fees_entry;
    double risk_amount;
    uint64_t open_ns;
    double entry_score, entry_edge_bps, entry_cost_bps, entry_threshold;
    double entry_comps[COMP_COUNT];
    double entry_opt_delta, entry_spot;
    int probe, arm, regime, param_epoch;
    char strategy[32], agent[32], trade_uid[48];
    char broker_order_id[64];
    int option_slot;
    char option_symbol[40], option_type;
    double strike;
    char expiry[16];
    double qty_filled;
    double pending_limit;
    uint64_t pending_since_ns;
    char exit_reason[32];
    double exit_score;
    double unrealized;
    uint64_t last_mark_ns;
    uint64_t exit_retry_ns;
} Position;

typedef struct {
    char uid[48];
    int asset;
    char asset_name[8];
    char venue[48];
    char strategy[32];
    char agent[32];
    int side;
    double qty;
    double entry_price, exit_price;
    uint64_t entry_ns, exit_ns, hold_ms;
    double pnl_gross, fees, pnl_net, return_pct;
    double entry_score, exit_score;
    char exit_reason[32];
    int probe;
    char option_symbol[40];
    double entry_notional;
    double entry_comps[COMP_COUNT];
    int arm, regime, param_epoch;
    uint64_t seq;
} TradeRecord;

typedef struct {
    uint64_t ts_ns, seq;
    int asset;
    char agent[32];
    char indicator[24];
    double score, threshold, edge_bps, cost_bps;
    int action;
    char regime[16];
    double comps[COMP_COUNT];
    double features[8];
    char note[96];
} SignalLog;

typedef struct {
    uint64_t ts_ns, seq;
    char severity[12];
    char source[24];
    char title[96];
    char message[256];
    int acknowledged;
} Alert;

typedef struct {
    uint64_t ts_ns;
    double crypto_equity, options_equity, total_equity;
    double crypto_realized, options_realized;
    double fees, exposure;
} EquityPoint;

typedef struct {
    int id;
    char topic[32];
    char asset[8];
    char title[128];
    char content[768];
    char tags[160];
    double importance;
} KnowledgeItem;

typedef struct {
    uint64_t ts_ns;
    char kind[24];
    char content[256];
    double importance;
} MemEntry;

typedef struct {
    int id;
    char name[32];
    char role[96];
    AgentKind kind;
    char model[128];
    char skills[320];
    char tools[320];
    char knowledge_ref[64];
    char status[32];

    uint64_t runs;
    uint64_t decisions;
    long trades, wins, losses;
    double gross_pnl, net_pnl, fees;
    double avg_latency_us, last_latency_us;
    double max_dd;
    uint64_t last_run_ns;
    char last_summary[256];
    MemEntry mem[AGENT_MEM_MAX];
    int mem_head, mem_count;

    int proposals;
    int applied;
    double attributed_pnl;
    uint64_t attributed_trades;
    char last_ai_action[192];
} Agent;

typedef struct {
    char name[24];
    char url[192];
    int connected;
    int ever_connected;
    uint64_t last_msg_ns, last_connect_ns;
    uint64_t msg_count;
    int reconnects;
    char last_error[192];
    char subscriptions[256];
} FeedStatus;

typedef struct {
    uint64_t ts_ns, seq;
    char agent[32];
    char trigger[32];
    char model[128];
    char summary[512];
    char applied_text[256];
    int ok;
    int applied;
    uint64_t latency_ms;
} Reflection;

typedef struct {
    int asset;
    int is_entry;
    int option_slot;
    char symbol[40];
    char side[8];
    int qty;
    double limit_price;
    double ref_price;
    double ref_score;
    double ref_edge_bps;
    double ref_cost_bps;
    double ref_comps[COMP_COUNT];
    int probe, arm, regime, param_epoch;
    char trade_uid[48];
    char strategy[32], agent[32];
    char exit_reason[32];
    uint64_t created_ns;
} ExecRequest;

typedef struct {
    uint64_t started_ns;
    pthread_mutex_t mu;
    Config *cfg;
    int initialized;
    int shutting_down;

    AssetInfo assets[ASSET_COUNT];
    StrategyState states[ASSET_COUNT];
    Policy policies[ASSET_COUNT];
    OptionContract options[ASSET_COUNT][OPTION_SLOTS];
    Position positions[ASSET_COUNT];

    /* Sleeve ledgers */
    double crypto_equity, crypto_initial, crypto_realized, crypto_fees, crypto_peak;
    double crypto_day_start; char crypto_day[16];
    double options_equity, options_buying_power, options_options_bp, options_initial;
    double options_broker_equity;
    double options_realized, options_fees, options_peak;
    double options_day_start; char options_day[16];
    double options_unrealized;
    int options_account_ok;
    char options_account_status[128];
    uint64_t last_account_sync_ns;

    /* Risk / market state */
    double risk_multiplier;
    int market_open;
    uint64_t next_open_ns, next_close_ns;
    char market_status[96];
    uint64_t last_clock_ns;
    int clock_valid;
    int halt_new_entries;
    char halt_reason[160];
    uint64_t halt_until_ns;

    /* Runtime counters */
    uint64_t ticks[ASSET_COUNT];
    uint64_t decisions[ASSET_COUNT];
    uint64_t trades_count[ASSET_COUNT];
    double latency_ema_us, latency_max_us;
    uint64_t signals_emitted;
    uint64_t orders_sent;

    Agent agents[AGENT_COUNT_MAX];
    int n_agents;
    KnowledgeItem knowledge[KNOWLEDGE_MAX];
    int n_knowledge;

    TradeRecord trades[TRADES_MAX];
    int trade_head, trade_count;
    uint64_t trade_seq;

    SignalLog signals[SIGNALS_MAX];
    int signal_head, signal_count;
    uint64_t signal_seq;

    Alert alerts[ALERTS_MAX];
    int alert_head, alert_count;
    uint64_t alert_seq;

    EquityPoint equity[EQUITY_HIST_MAX];
    int eq_head, eq_count;

    FeedStatus feeds[FEEDS_MAX];
    int n_feeds;

    Reflection reflections[REFLECTIONS_MAX];
    int refl_head, refl_count;
    uint64_t refl_seq;

    /* AI agent state */
    int ai_enabled;
    int ai_busy;
    int ai_runs, ai_ok, ai_errors;
    uint64_t ai_last_strategist_ns, ai_last_risk_ns, ai_last_ok_ns;
    char ai_status[192];
    char ai_model[128];
    char ai_cli[512];
    int ai_risk_active;

    /* Runtime auto-tune / validation controller */
    int tune_active;
    int tune_pending;
    int tune_passed;
    int tune_adjustments;
    uint64_t tune_started_ns;
    uint64_t tune_last_eval_seq;

    /* Option execution / data */
    int options_exec_alpaca;
    int options_data_ok;
    char options_exec_note[160];
    int options_chain_version;
    uint64_t options_chain_refresh_ns;
    uint64_t last_equity_sample_ns;
    uint64_t last_market_sample_ns;
    uint64_t last_policy_save_ns;
    uint64_t last_perf_save_ns;

    /* price feeds */
    uint64_t option_sub_version;
} Engine;

#endif
