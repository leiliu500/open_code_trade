#ifndef KESTREL_STRATEGY_H
#define KESTREL_STRATEGY_H

#include "types.h"
#include "util.h"

void strategy_state_init(StrategyState *st);
void strategy_policy_default(int asset, Policy *p);
void strategy_update(int asset, StrategyState *st, const Tick *tick, const Policy *p,
                     uint64_t now_ns, double crypto_cost_bps);
void strategy_apply_completed_trade(int asset, Policy *p, double net_pnl, double gross_pnl,
                                    double fees, double return_pct, double notional,
                                    const double comps[COMP_COUNT], int arm, int regime,
                                    uint64_t now_ns);
int strategy_choose_arm(const Policy *p);
const char *regime_name(int regime);
double strategy_effective_threshold(const Policy *p, const StrategyState *st, uint64_t now_ns);
void policy_to_json(StrBuf *sb, const Policy *p);
int policy_from_json(int asset, const char *json, Policy *p);

#endif
