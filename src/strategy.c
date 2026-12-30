#include "strategy.h"
#include "util.h"
#include "json.h"

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static double alpha_tau(double dt, double tau) {
    if (tau <= 0.0) return 1.0;
    double a = 1.0 - exp(-dt / tau);
    return clampd(a, 0.0, 1.0);
}

static double clamp1(double x) {
    return clampd(x, -1.0, 1.0);
}

const char *regime_name(int regime) {
    switch (regime) {
        case REGIME_TREND_UP: return "TREND_UP";
        case REGIME_TREND_DOWN: return "TREND_DOWN";
        case REGIME_VOLATILE: return "VOLATILE";
        default: return "CALM_RANGE";
    }
}

void strategy_state_init(StrategyState *st) {
    memset(st, 0, sizeof(*st));
    st->regime = REGIME_CALM;
    snprintf(st->regime_name, sizeof(st->regime_name), "CALM_RANGE");
}

void strategy_policy_default(int asset, Policy *p) {
    memset(p, 0, sizeof(*p));
    p->cost_mult = 1.05;
    p->base_notional = 5000.0;
    p->max_contracts = 1;
    p->version = 1;
    p->arm = 1;
    for (int i = 0; i < 4; i++) p->regime_adj[i] = 0.0;
    for (int i = 0; i < 3; i++) {
        p->arm_pulls[i] = 0;
        p->arm_reward[i] = 0;
        p->arm_reward_sq[i] = 0;
    }
    switch (asset) {
        case ASSET_BTC:
            snprintf(p->strategy_name, sizeof(p->strategy_name), "PCM");
            snprintf(p->indicator_short, sizeof(p->indicator_short), "Pulse Cascade");
            p->threshold = p->threshold_initial = 0.30;
            p->threshold_min = 0.15; p->threshold_max = 0.60; p->probe_floor = 0.15;
            p->exit_threshold = 0.80;
            p->cost_mult = 2.00;
            p->w[0] = 1.00; p->w[1] = 0.65; p->w[2] = 0.40; p->w[3] = 0.10; p->w[4] = 0.35; p->w[5] = 0.25;
            p->expected_move_bps = 35.0;
            p->sl_atr = 3.0; p->tp_atr = 5.0; p->trail_atr = 2.2;
            p->min_stop_bps = 18.0; p->min_tp_bps = 32.0;
            p->max_hold_s = 600.0; p->cooldown_s = 150.0; p->probe_after_s = 900.0; p->min_hold_s = 180.0;
            p->tau_fast = 20.0; p->tau_med = 120.0; p->tau_slow = 480.0;
            p->base_notional = 5000.0;
            break;
        case ASSET_ETH:
            snprintf(p->strategy_name, sizeof(p->strategy_name), "FCO");
            snprintf(p->indicator_short, sizeof(p->indicator_short), "Flow Compression");
            p->threshold = p->threshold_initial = 0.28;
            p->threshold_min = 0.14; p->threshold_max = 0.60; p->probe_floor = 0.14;
            p->exit_threshold = 0.80;
            p->cost_mult = 2.00;
            p->w[0] = 0.95; p->w[1] = 0.75; p->w[2] = 0.35; p->w[3] = 0.10; p->w[4] = 0.30; p->w[5] = 0.30;
            p->expected_move_bps = 40.0;
            p->sl_atr = 3.2; p->tp_atr = 5.5; p->trail_atr = 2.4;
            p->min_stop_bps = 24.0; p->min_tp_bps = 42.0;
            p->max_hold_s = 540.0; p->cooldown_s = 150.0; p->probe_after_s = 900.0; p->min_hold_s = 160.0;
            p->tau_fast = 18.0; p->tau_med = 100.0; p->tau_slow = 420.0;
            p->base_notional = 5000.0;
            break;
        case ASSET_SOL:
            snprintf(p->strategy_name, sizeof(p->strategy_name), "VSL");
            snprintf(p->indicator_short, sizeof(p->indicator_short), "Velocity Shock");
            p->threshold = p->threshold_initial = 0.26;
            p->threshold_min = 0.13; p->threshold_max = 0.60; p->probe_floor = 0.13;
            p->exit_threshold = 0.80;
            p->cost_mult = 2.20;
            p->w[0] = 1.00; p->w[1] = 0.50; p->w[2] = 0.35; p->w[3] = 0.35; p->w[4] = 0.45; p->w[5] = 0.20;
            p->expected_move_bps = 50.0;
            p->sl_atr = 3.4; p->tp_atr = 6.0; p->trail_atr = 2.6;
            p->min_stop_bps = 36.0; p->min_tp_bps = 64.0;
            p->max_hold_s = 420.0; p->cooldown_s = 180.0; p->probe_after_s = 900.0; p->min_hold_s = 140.0;
            p->tau_fast = 12.0; p->tau_med = 70.0; p->tau_slow = 300.0;
            p->base_notional = 4000.0;
            break;
        case ASSET_SPY:
            snprintf(p->strategy_name, sizeof(p->strategy_name), "GPD");
            snprintf(p->indicator_short, sizeof(p->indicator_short), "Gamma Pin Drift");
            p->threshold = p->threshold_initial = 0.19;
            p->threshold_min = 0.10; p->threshold_max = 0.50; p->probe_floor = 0.10;
            p->exit_threshold = 0.26;
            p->w[0] = 0.95; p->w[1] = 0.55; p->w[2] = 0.30; p->w[3] = 0.00; p->w[4] = 0.45; p->w[5] = 0.20;
            p->expected_move_bps = 20.0;
            p->cost_mult = 1.50;
            p->opt_tp_pct = 0.30; p->opt_sl_pct = 0.18; p->opt_trail_pct = 0.10; p->opt_max_hold_s = 900.0;
            p->cooldown_s = 45.0; p->probe_after_s = 300.0;
            p->tau_fast = 5.0; p->tau_med = 15.0; p->tau_slow = 50.0;
            p->max_contracts = 1;
            break;
        case ASSET_QQQ:
            snprintf(p->strategy_name, sizeof(p->strategy_name), "NTC");
            snprintf(p->indicator_short, sizeof(p->indicator_short), "Nasdaq Thrust");
            p->threshold = p->threshold_initial = 0.18;
            p->threshold_min = 0.09; p->threshold_max = 0.50; p->probe_floor = 0.095;
            p->exit_threshold = 0.25;
            p->w[0] = 1.00; p->w[1] = 0.55; p->w[2] = 0.40; p->w[3] = 0.45; p->w[4] = 0.00; p->w[5] = 0.20;
            p->expected_move_bps = 28.0;
            p->cost_mult = 1.50;
            p->opt_tp_pct = 0.38; p->opt_sl_pct = 0.20; p->opt_trail_pct = 0.12; p->opt_max_hold_s = 720.0;
            p->cooldown_s = 40.0; p->probe_after_s = 270.0;
            p->tau_fast = 4.0; p->tau_med = 12.0; p->tau_slow = 35.0;
            p->max_contracts = 1;
            break;
        default:
            break;
    }
}

static void hist_push(StrategyState *st, double v) {
    st->hist[st->hist_pos] = v;
    st->hist_pos = (st->hist_pos + 1) % 128;
    if (st->hist_n < 512) st->hist_n++;
}

static void hist_range(const StrategyState *st, double *hi, double *lo) {
    double h = -1e300, l = 1e300;
    for (int i = 0; i < st->hist_n; i++) {
        double v = st->hist[i];
        if (v > h) h = v;
        if (v < l) l = v;
    }
    if (st->hist_n == 0) { h = l = 0; }
    *hi = h; *lo = l;
}

void strategy_update(int asset, StrategyState *st, const Tick *tick, const Policy *p,
                     uint64_t now_ns, double crypto_cost_bps) {
    double bid = tick->bid, ask = tick->ask, last = tick->last, mark = tick->mark;
    double mid = 0.0;
    if (tick->has_bid_ask && bid > 0 && ask > 0 && ask >= bid) mid = (bid + ask) * 0.5;
    else if (last > 0) mid = last;
    else if (mark > 0) mid = mark;
    if (mid <= 0) return;

    double ts = (double)(tick->ts_ns ? tick->ts_ns : now_ns) / 1e9;
    double base_vol = p->expected_move_bps / 55.0;
    if (base_vol < 0.25) base_vol = 0.25;
    st->base_vol = base_vol;

    if (!st->initialized) {
        st->initialized = 1;
        st->last_tick_ns = tick->ts_ns ? tick->ts_ns : now_ns;
        st->ema_short = st->ema_fast = st->ema_med = st->ema_slow = st->vwap = mid;
        st->prev_mid = mid;
        st->prev_ema_fast = mid;
        st->prev_volume = tick->volume;
        st->ema_volume = 1.0;
        st->intensity_ema = 1.0;
        st->var_short = st->var_slow = base_vol * base_vol;
        st->vol_bps = st->vol_slow_bps = base_vol;
        st->compression = 0.0;
        st->hist_n = 0; st->hist_pos = 0;
        hist_push(st, mid);
        st->updates = 1;
        st->last_score = 0; st->last_edge_bps = 0; st->last_threshold = p->threshold; st->last_eff_threshold = p->threshold;
        st->last_cost_bps = crypto_cost_bps;
        return;
    }

    uint64_t ts_ns = tick->ts_ns ? tick->ts_ns : now_ns;
    double dt_raw = (double)(ts_ns - st->last_tick_ns) / 1e9;
    if (dt_raw < 0.0) dt_raw = 0.0;
    double dt = clampd(dt_raw, 0.02, 5.0);
    st->dt = dt;
    st->last_tick_ns = ts_ns;

    double a_short = alpha_tau(dt, fmin(1.0, p->tau_fast * 0.33));
    double a_fast = alpha_tau(dt, p->tau_fast);
    double a_med = alpha_tau(dt, p->tau_med);
    double a_slow = alpha_tau(dt, p->tau_slow);
    double a_flow = alpha_tau(dt, fmax(2.0, p->tau_fast * 0.35));

    double prev_mid = st->prev_mid > 0 ? st->prev_mid : mid;
    double ret_bps = (mid / prev_mid - 1.0) * 10000.0;
    double sqrt_dt = sqrt(fmax(dt, 0.005));
    double ret_sec = ret_bps / sqrt_dt;

    st->var_short += a_med * (ret_sec * ret_sec - st->var_short);
    if (st->var_short < 1e-6) st->var_short = 1e-6;
    st->vol_bps = sqrt(st->var_short);
    st->var_slow += a_slow * (ret_sec * ret_sec - st->var_slow);
    if (st->var_slow < 1e-6) st->var_slow = 1e-6;
    st->vol_slow_bps = sqrt(st->var_slow);

    st->prev_ema_fast = st->ema_fast;
    st->ema_short += a_short * (mid - st->ema_short);
    st->ema_fast += a_fast * (mid - st->ema_fast);
    st->ema_med += a_med * (mid - st->ema_med);
    st->ema_slow += a_slow * (mid - st->ema_slow);
    st->vwap += a_slow * (mid - st->vwap);

    /* flow + microprice */
    double flow = 0.0, micro_dev = 0.0;
    if (tick->bid_qty > 0 && tick->ask_qty > 0) {
        double tot = tick->bid_qty + tick->ask_qty;
        flow = clamp1((tick->bid_qty - tick->ask_qty) / tot);
        double micro = (ask * tick->bid_qty + bid * tick->ask_qty) / tot;
        micro_dev = (micro - mid) / mid * 10000.0;
    }
    st->flow_ema += a_flow * (flow - st->flow_ema);
    st->micro_ema_dev += a_flow * (micro_dev - st->micro_ema_dev);

    /* volume/intensity */
    double vol_delta = 0.0;
    if (tick->volume > 0) {
        if (asset >= ASSET_SPY) {
            vol_delta = tick->volume;
        } else if (tick->volume >= st->prev_volume) {
            vol_delta = tick->volume - st->prev_volume;
        }
        st->prev_volume = tick->volume;
    }
    if (vol_delta > 0) {
        if (st->ema_volume < 1e-9) st->ema_volume = vol_delta;
        double ratio = vol_delta / st->ema_volume;
        st->intensity_ema += a_fast * (clampd(ratio, 0.0, 12.0) - st->intensity_ema);
        st->ema_volume += a_med * (vol_delta - st->ema_volume);
    }

    hist_push(st, mid);
    double hi, lo;
    hist_range(st, &hi, &lo);
    double range_pos = 0.0;
    if (hi > lo) range_pos = clamp1((mid - lo) / (hi - lo) * 2.0 - 1.0);
    st->range_pos = range_pos;

    double spread_bps = 2.0;
    if (tick->has_bid_ask && bid > 0 && ask >= bid) {
        spread_bps = (ask - bid) / mid * 10000.0;
        if (spread_bps < 0.02) spread_bps = 0.02;
        if (spread_bps > 200.0) spread_bps = 200.0;
    }
    st->spread_bps = spread_bps;

    double scale_slow = fmax(0.6, st->vol_bps * sqrt(fmax(p->tau_slow, 1.0)) * 1.15);
    double scale_med = fmax(0.4, st->vol_bps * sqrt(fmax(p->tau_med, 0.5)) * 1.10);
    double scale_fast = fmax(0.25, st->vol_bps * sqrt(fmax(dt, 0.5)) * 1.25);

    double fast_mom = (st->ema_short / st->ema_fast - 1.0) * 10000.0;
    double med_mom = (st->ema_fast / st->ema_med - 1.0) * 10000.0;
    double slow_mom = (st->ema_med / st->ema_slow - 1.0) * 10000.0;
    double z_fast = tanh(fast_mom / scale_fast);
    double z_med = tanh(med_mom / scale_med);
    double z_slow = tanh(slow_mom / scale_slow);
    double flow_n = clamp1(st->flow_ema * 1.35);
    double micro_n = tanh(st->micro_ema_dev / fmax(0.25, st->vol_bps * 0.8));
    double carry_n = clamp1(-tanh(tick->funding / 0.0001));

    double slope_bps = (st->ema_fast - st->prev_ema_fast) / st->ema_fast * 10000.0;
    double slope_norm = slope_bps / fmax(0.2, st->vol_bps * sqrt_dt);
    double accel_raw = slope_norm - st->slope_prev;
    st->slope_prev = slope_norm;
    st->accel_ema += a_fast * (clamp1(accel_raw * 0.5) - st->accel_ema);
    double accel_n = clamp1(st->accel_ema * 1.4);

    double shock = tanh(ret_bps / fmax(0.25, st->vol_bps * sqrt_dt) * 0.75);
    st->shock_ema += a_fast * (shock - st->shock_ema);
    double shock_n = clamp1(st->shock_ema);

    double vol_ratio = st->vol_bps / fmax(0.08, st->vol_slow_bps);
    st->vol_ratio = vol_ratio;
    st->compression = clampd(1.0 - (vol_ratio - 0.55) / 1.2, 0.0, 1.0);
    st->expansion = tanh((vol_ratio - 1.0) * 1.6);
    double exhaustion = clamp1(-z_fast * 1.15);
    double slow_ext = tanh((mid / st->ema_slow - 1.0) * 10000.0 / scale_slow);
    double intensity_n = tanh((st->intensity_ema - 0.9) * 0.9);
    double burst_dir = (z_fast >= 0 ? 1.0 : -1.0);
    double intensity_signed = clamp1(intensity_n * burst_dir);
    double short_dir = (mid >= st->ema_fast) ? 1.0 : -1.0;

    double c[COMP_COUNT] = {0};
    double raw = 0.0;
    switch (asset) {
        case ASSET_BTC: {
            c[0] = tanh((0.55 * z_fast + 0.75 * z_med + 0.65 * z_slow) * 1.45);
            c[1] = clamp1(0.55 * micro_n + 0.45 * flow_n);
            c[2] = clamp1(0.65 * range_pos + 0.35 * slow_ext);
            c[3] = carry_n;
            c[4] = clamp1(0.60 * accel_n + 0.40 * shock_n);
            c[5] = exhaustion;
            break;
        }
        case ASSET_ETH: {
            double comp = st->compression;
            c[0] = clamp1(tanh(slow_ext * 1.35) * (0.55 + 0.85 * comp) + 0.15 * z_med);
            c[1] = clamp1(flow_n * (0.65 + 0.55 * comp) + 0.30 * micro_n);
            c[2] = clamp1(0.75 * range_pos + 0.25 * z_slow);
            c[3] = carry_n;
            c[4] = clamp1(0.65 * accel_n + 0.35 * shock_n);
            c[5] = clamp1(exhaustion * (0.55 + 0.45 * (1.0 - comp)));
            break;
        }
        case ASSET_SOL: {
            double ladder = 0.45 * z_fast + 0.35 * z_med + 0.25 * z_slow;
            c[0] = clamp1(tanh(ladder * 1.8) + 0.25 * shock_n);
            c[1] = clamp1(0.55 * flow_n + 0.45 * micro_n);
            c[2] = range_pos;
            c[3] = intensity_signed;
            c[4] = clamp1(0.55 * accel_n + 0.45 * shock_n);
            c[5] = clamp1(0.85 * exhaustion);
            break;
        }
        case ASSET_SPY: {
            double drift = 0.30 * z_fast + 0.62 * z_med + 0.52 * z_slow;
            c[0] = tanh(drift * 1.40);
            c[1] = clamp1(0.55 * flow_n + 0.45 * micro_n);
            c[2] = clamp1(0.55 * range_pos - 0.45 * slow_ext + 0.15 * tanh((mid / st->vwap - 1.0) * 10000.0 / scale_slow));
            c[3] = 0.0;
            c[4] = clamp1(0.65 * accel_n + 0.35 * shock_n);
            c[5] = clamp1(0.85 * exhaustion);
            break;
        }
        case ASSET_QQQ: {
            double thrust = 0.48 * z_fast + 0.58 * z_med + 0.35 * z_slow;
            c[0] = tanh(thrust * 1.60);
            c[1] = clamp1(0.62 * range_pos + 0.38 * tanh(z_slow * 1.25));
            c[2] = clamp1(0.58 * flow_n + 0.42 * micro_n);
            c[3] = clamp1(0.68 * accel_n + 0.32 * shock_n);
            c[4] = 0.0;
            c[5] = clamp1(0.80 * exhaustion);
            break;
        }
        default: break;
    }
    for (int i = 0; i < COMP_COUNT; i++) {
        c[i] = clamp1(c[i]);
        st->comps[i] = c[i];
        raw += p->w[i] * c[i];
    }
    double score = tanh(raw * 0.95);
    st->last_raw = raw;
    st->last_score = score;

    double edge_bps = fabs(score) * p->expected_move_bps;
    st->last_edge_bps = edge_bps;
    st->last_cost_bps = (asset >= ASSET_SPY) ? spread_bps : crypto_cost_bps;
    st->strength = fabs(score);

    st->z_fast = z_fast; st->z_med = z_med; st->z_slow = z_slow;
    st->flow_n = flow_n; st->micro_n = micro_n; st->carry_n = carry_n;
    st->accel_n = accel_n; st->shock_n = shock_n;

    st->features[0] = z_fast;
    st->features[1] = z_med;
    st->features[2] = z_slow;
    st->features[3] = flow_n;
    st->features[4] = micro_n;
    st->features[5] = st->vol_bps;
    st->features[6] = st->compression;
    st->features[7] = st->intensity_ema;

    int long_vol = st->vol_slow_bps > 1e-6 ? 1 : 0;
    if (long_vol && st->vol_bps > 1.6 * st->vol_slow_bps) st->regime = REGIME_VOLATILE;
    else if (z_med > 0.35 || (z_med > 0.15 && z_slow > 0.3)) st->regime = REGIME_TREND_UP;
    else if (z_med < -0.35 || (z_med < -0.15 && z_slow < -0.3)) st->regime = REGIME_TREND_DOWN;
    else st->regime = REGIME_CALM;
    snprintf(st->regime_name, sizeof(st->regime_name), "%s", regime_name(st->regime));

    double risk_unit = fmax(1.0, st->vol_bps * sqrt(fmax(p->tau_med * 2.0, 2.0)));
    st->risk_unit_bps = risk_unit;
    st->stop_bps = fmax(p->min_stop_bps, p->sl_atr * risk_unit);
    st->tp_bps = fmax(p->min_tp_bps, p->tp_atr * risk_unit);
    st->trail_bps = fmax(risk_unit * p->trail_atr, st->tp_bps * 0.35);
    st->last_threshold = p->threshold;
    st->updates++;
    st->prev_mid = mid;
    (void)short_dir;
    (void)ts;
}

double strategy_effective_threshold(const Policy *p, const StrategyState *st, uint64_t now_ns) {
    double thr = p->threshold + p->regime_adj[st->regime];
    double probe_start = p->last_trade_ns;
    if (probe_start <= 0.0) probe_start = now_ns / 1e9 - p->probe_after_s * 0.35;
    double idle = now_ns / 1e9 - probe_start;
    /* Hold the full threshold until the probe window is 70% elapsed, matching
       probe_due() so every relaxed-threshold entry is also sized as a probe.
       The floor is kept close to the current threshold so learned/AI tightening
       is not silently erased by probe decay. */
    double frac = 0.0;
    if (p->probe_after_s > 0 && idle > p->probe_after_s * 0.70) {
        frac = clampd((idle - p->probe_after_s * 0.70) / (p->probe_after_s * 0.30), 0.0, 1.0);
    }
    double floor_thr = fmax(p->probe_floor, p->threshold * 0.75);
    /* Inactivity relaxes toward the probe floor, never below it. */
    double eff = thr - (thr - floor_thr) * frac * 0.65;
    if (eff < p->threshold_min) eff = p->threshold_min;
    if (eff > p->threshold_max) eff = p->threshold_max;
    return eff;
}

int strategy_choose_arm(const Policy *p) {
    uint64_t total = p->arm_pulls[0] + p->arm_pulls[1] + p->arm_pulls[2];
    int best = 1;
    double best_score = -1e300;
    for (int i = 0; i < 3; i++) {
        if (p->arm_pulls[i] == 0) return i; /* optimistic exploration */
        double mean = p->arm_reward[i] / (double)p->arm_pulls[i];
        double var = p->arm_reward_sq[i] / (double)p->arm_pulls[i] - mean * mean;
        if (var < 0.0) var = 0.0;
        double ucb = mean + 0.35 * sqrt(log((double)total + 1.0) / (double)p->arm_pulls[i]) + 0.05 * sqrt(var);
        if (ucb > best_score) { best_score = ucb; best = i; }
    }
    return best;
}

void strategy_apply_completed_trade(int asset, Policy *p, double net_pnl, double gross_pnl,
                                    double fees, double return_pct, double notional,
                                    const double comps[COMP_COUNT], int arm, int regime,
                                    uint64_t now_ns) {
    (void)asset;
    p->trades++;
    if (net_pnl > 0) p->wins++; else p->losses++;
    p->gross_pnl += gross_pnl;
    p->net_pnl += net_pnl;
    p->fees_paid += fees;
    p->last_trade_ns = now_ns / 1e9;

    double denom = notional > 1.0 ? notional : 1.0;
    double outcome_bps = clampd(net_pnl / denom * 10000.0, -80.0, 80.0);
    double ret_clamped = clampd(return_pct, -25.0, 25.0);
    double signal = outcome_bps >= 0.0 ? 1.0 : -1.0;
    double exp_unit = return_pct; /* percent, used for expectancies */
    p->ema_expectancy = p->trades <= 1 ? exp_unit : 0.90 * p->ema_expectancy + 0.10 * exp_unit;

    /* Bounded online gradient on strategy weights from realized net outcome. */
    double lr = 0.0009;
    for (int i = 0; i < COMP_COUNT; i++) {
        if (i == 3 && fabs(comps[i]) < 1e-9) continue;
        p->w[i] += lr * outcome_bps * comps[i] * signal * 0.15 + lr * ret_clamped * comps[i] * 0.08;
        p->w[i] = clampd(p->w[i], 0.0, 2.5);
    }
    /* Keep at least some directional weight; if all collapse, restore defaults mildly. */
    double wsum = 0;
    for (int i = 0; i < COMP_COUNT; i++) wsum += p->w[i];
    if (wsum < 0.25) {
        Policy def;
        strategy_policy_default(asset, &def);
        for (int i = 0; i < COMP_COUNT; i++) p->w[i] = 0.5 * p->w[i] + 0.5 * def.w[i];
    }

    /* Adaptive threshold: good net expectancy relaxes toward base, poor tightens (bounded). */
    if (p->trades >= 3) {
        double delta = 0.0;
        if (p->ema_expectancy < -0.15) delta = 0.012;
        else if (p->ema_expectancy > 0.20) delta = -0.004;
        p->threshold = clampd(p->threshold + delta, p->threshold_min, p->threshold_max);
    }

    /* UCB bandit reward: net return percent, centered. */
    if (arm >= 0 && arm < 3) {
        p->arm_pulls[arm]++;
        double reward = clampd(return_pct, -15.0, 15.0);
        p->arm_reward[arm] += reward;
        p->arm_reward_sq[arm] += reward * reward;
    }
    p->arm = strategy_choose_arm(p);

    /* Regime-specific threshold adjustment, bounded. */
    if (regime >= 0 && regime < 4) {
        double d = (net_pnl > 0) ? -0.004 : 0.006;
        p->regime_adj[regime] = clampd(p->regime_adj[regime] + d, -0.08, 0.10);
    }
    p->version++;
    p->last_update_ns = now_ns / 1e9;

    /* Gentle weight decay toward defaults prevents drift into extreme policies. */
    Policy def;
    strategy_policy_default(asset, &def);
    for (int i = 0; i < COMP_COUNT; i++) {
        p->w[i] = clampd(0.997 * p->w[i] + 0.003 * def.w[i], 0.0, 2.5);
    }
}

void policy_to_json(StrBuf *sb, const Policy *p) {
    sb_append(sb, "{");
    sb_printf(sb, "\"threshold\":%.10g,\"threshold_min\":%.10g,\"threshold_max\":%.10g,\"threshold_initial\":%.10g,",
              p->threshold, p->threshold_min, p->threshold_max, p->threshold_initial);
    sb_printf(sb, "\"probe_floor\":%.10g,\"exit_threshold\":%.10g,\"expected_move_bps\":%.10g,\"cost_mult\":%.10g,",
              p->probe_floor, p->exit_threshold, p->expected_move_bps, p->cost_mult);
    sb_append(sb, "\"w\":[");
    for (int i = 0; i < COMP_COUNT; i++) sb_printf(sb, "%s%.10g", i ? "," : "", p->w[i]);
    sb_append(sb, "],");
    sb_printf(sb, "\"sl_atr\":%.10g,\"tp_atr\":%.10g,\"trail_atr\":%.10g,\"min_stop_bps\":%.10g,\"min_tp_bps\":%.10g,",
              p->sl_atr, p->tp_atr, p->trail_atr, p->min_stop_bps, p->min_tp_bps);
    sb_printf(sb, "\"max_hold_s\":%.10g,\"cooldown_s\":%.10g,\"probe_after_s\":%.10g,\"min_hold_s\":%.10g,\"base_notional\":%.10g,\"tuning_ver\":3,",
              p->max_hold_s, p->cooldown_s, p->probe_after_s, p->min_hold_s, p->base_notional);
    sb_printf(sb, "\"tau_fast\":%.10g,\"tau_med\":%.10g,\"tau_slow\":%.10g,", p->tau_fast, p->tau_med, p->tau_slow);
    sb_printf(sb, "\"opt_tp_pct\":%.10g,\"opt_sl_pct\":%.10g,\"opt_trail_pct\":%.10g,\"opt_max_hold_s\":%.10g,\"max_contracts\":%d,",
              p->opt_tp_pct, p->opt_sl_pct, p->opt_trail_pct, p->opt_max_hold_s, p->max_contracts);
    sb_printf(sb, "\"trades\":%ld,\"wins\":%ld,\"losses\":%ld,\"gross_pnl\":%.10g,\"net_pnl\":%.10g,\"fees_paid\":%.10g,\"ema_expectancy\":%.10g,",
              p->trades, p->wins, p->losses, p->gross_pnl, p->net_pnl, p->fees_paid, p->ema_expectancy);
    sb_printf(sb, "\"last_trade_ns\":%.10g,\"last_update_ns\":%.10g,\"arm\":%d,", p->last_trade_ns, p->last_update_ns, p->arm);
    sb_append(sb, "\"arm_pulls\":[");
    for (int i = 0; i < 3; i++) sb_printf(sb, "%s%llu", i ? "," : "", (unsigned long long)p->arm_pulls[i]);
    sb_append(sb, "],\"arm_reward\":[");
    for (int i = 0; i < 3; i++) sb_printf(sb, "%s%.10g", i ? "," : "", p->arm_reward[i]);
    sb_append(sb, "],\"arm_reward_sq\":[");
    for (int i = 0; i < 3; i++) sb_printf(sb, "%s%.10g", i ? "," : "", p->arm_reward_sq[i]);
    sb_append(sb, "],\"regime_adj\":[");
    for (int i = 0; i < 4; i++) sb_printf(sb, "%s%.10g", i ? "," : "", p->regime_adj[i]);
    sb_append(sb, "],");
    sb_printf(sb, "\"version\":%d,\"ai_influenced\":%d,\"strategy\":", p->version, p->ai_influenced);
    sb_append_json_str(sb, p->strategy_name);
    sb_append(sb, ",\"last_ai_note\":");
    sb_append_json_str(sb, p->last_ai_note);
    sb_append(sb, "}");
}

static double jd(const JDOM *d, const JNode *o, const char *k, double def) {
    const JNode *n = jget(d, o, k);
    return n ? jnum(n, def) : def;
}

int policy_from_json(int asset, const char *json, Policy *p) {
    if (!json || !*json) return -1;
    size_t len = strlen(json);
    char *buf = malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, json, len + 1);
    JNode pool[512];
    JDOM dom;
    int ok = jdom_parse_json(&dom, pool, 512, buf, (int)len);
    if (ok != 0) { free(buf); return -1; }
    const JNode *o = &dom.nodes[dom.root];
    Policy def;
    strategy_policy_default(asset, &def);
    *p = def;
    if (o->type != J_OBJ) { free(buf); return -1; }
    p->threshold = jd(&dom, o, "threshold", p->threshold);
    p->threshold_min = jd(&dom, o, "threshold_min", p->threshold_min);
    p->threshold_max = jd(&dom, o, "threshold_max", p->threshold_max);
    p->threshold_initial = jd(&dom, o, "threshold_initial", p->threshold_initial);
    p->probe_floor = jd(&dom, o, "probe_floor", p->probe_floor);
    p->exit_threshold = jd(&dom, o, "exit_threshold", p->exit_threshold);
    p->expected_move_bps = jd(&dom, o, "expected_move_bps", p->expected_move_bps);
    p->cost_mult = jd(&dom, o, "cost_mult", p->cost_mult);
    const JNode *w = jget(&dom, o, "w");
    if (w && w->type == J_ARR) {
        for (int i = 0; i < COMP_COUNT; i++) {
            const JNode *n = jidx(&dom, w, i);
            if (n) p->w[i] = clampd(jnum(n, p->w[i]), 0.0, 2.5);
        }
    }
    p->sl_atr = jd(&dom, o, "sl_atr", p->sl_atr);
    p->tp_atr = jd(&dom, o, "tp_atr", p->tp_atr);
    p->trail_atr = jd(&dom, o, "trail_atr", p->trail_atr);
    p->min_stop_bps = jd(&dom, o, "min_stop_bps", p->min_stop_bps);
    p->min_tp_bps = jd(&dom, o, "min_tp_bps", p->min_tp_bps);
    p->max_hold_s = jd(&dom, o, "max_hold_s", p->max_hold_s);
    p->cooldown_s = jd(&dom, o, "cooldown_s", p->cooldown_s);
    p->probe_after_s = jd(&dom, o, "probe_after_s", p->probe_after_s);
    p->min_hold_s = jd(&dom, o, "min_hold_s", p->min_hold_s);
    p->base_notional = jd(&dom, o, "base_notional", p->base_notional);
    int tuning_ver = (int)jd(&dom, o, "tuning_ver", 0);
    if (asset <= ASSET_SOL && tuning_ver < 3) {
        /* Pre-v3 crypto policies were tuned for sub-minute horizons whose score noise
           churned fees. Their learned statistics reflect a different signal, so reset
           the crypto policy cleanly to the v3 (slower horizon, fee-aware) defaults. */
        *p = def;
        free(buf);
        return 0;
    }
    p->tau_fast = jd(&dom, o, "tau_fast", p->tau_fast);
    p->tau_med = jd(&dom, o, "tau_med", p->tau_med);
    p->tau_slow = jd(&dom, o, "tau_slow", p->tau_slow);
    p->opt_tp_pct = jd(&dom, o, "opt_tp_pct", p->opt_tp_pct);
    p->opt_sl_pct = jd(&dom, o, "opt_sl_pct", p->opt_sl_pct);
    p->opt_trail_pct = jd(&dom, o, "opt_trail_pct", p->opt_trail_pct);
    p->opt_max_hold_s = jd(&dom, o, "opt_max_hold_s", p->opt_max_hold_s);
    p->max_contracts = (int)jd(&dom, o, "max_contracts", p->max_contracts);
    p->trades = (long)jd(&dom, o, "trades", (double)p->trades);
    p->wins = (long)jd(&dom, o, "wins", (double)p->wins);
    p->losses = (long)jd(&dom, o, "losses", (double)p->losses);
    p->gross_pnl = jd(&dom, o, "gross_pnl", p->gross_pnl);
    p->net_pnl = jd(&dom, o, "net_pnl", p->net_pnl);
    p->fees_paid = jd(&dom, o, "fees_paid", p->fees_paid);
    p->ema_expectancy = jd(&dom, o, "ema_expectancy", p->ema_expectancy);
    p->last_trade_ns = jd(&dom, o, "last_trade_ns", 0.0);
    p->last_update_ns = jd(&dom, o, "last_update_ns", 0.0);
    p->arm = clampi((int)jd(&dom, o, "arm", p->arm), 0, 2);
    const JNode *ap = jget(&dom, o, "arm_pulls");
    const JNode *ar = jget(&dom, o, "arm_reward");
    const JNode *asq = jget(&dom, o, "arm_reward_sq");
    if (ap && ap->type == J_ARR) for (int i = 0; i < 3; i++) { const JNode *n = jidx(&dom, ap, i); if (n) p->arm_pulls[i] = (uint64_t)jnum(n, 0); }
    if (ar && ar->type == J_ARR) for (int i = 0; i < 3; i++) { const JNode *n = jidx(&dom, ar, i); if (n) p->arm_reward[i] = jnum(n, 0); }
    if (asq && asq->type == J_ARR) for (int i = 0; i < 3; i++) { const JNode *n = jidx(&dom, asq, i); if (n) p->arm_reward_sq[i] = jnum(n, 0); }
    const JNode *ra = jget(&dom, o, "regime_adj");
    if (ra && ra->type == J_ARR) for (int i = 0; i < 4; i++) { const JNode *n = jidx(&dom, ra, i); if (n) p->regime_adj[i] = clampd(jnum(n, 0), -0.08, 0.10); }
    p->version = (int)jd(&dom, o, "version", p->version);
    p->ai_influenced = (int)jd(&dom, o, "ai_influenced", p->ai_influenced);
    const JNode *note = jget(&dom, o, "last_ai_note");
    if (note && note->type == J_STR) jstr_copy(note, p->last_ai_note, sizeof(p->last_ai_note));
    p->threshold = clampd(p->threshold, p->threshold_min, p->threshold_max);
    free(buf);
    return 0;
}
