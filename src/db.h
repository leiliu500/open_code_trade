#ifndef KESTREL_DB_H
#define KESTREL_DB_H

#include "types.h"

void db_start(Config *cfg);
void db_stop(void);
int db_is_connected(void);

/* Connect, apply sql/schema.sql, load persisted policies + knowledge. */
int db_bootstrap(Config *cfg, Policy policies[ASSET_COUNT],
                 KnowledgeItem *knowledge, int *n_knowledge, int max_knowledge);

void db_save_trade(const TradeRecord *t, double entry_threshold);
void db_save_order(const char *order_uid, const char *trade_uid, int asset,
                   const char *venue, const char *symbol, const char *side, double qty,
                   const char *order_type, double limit_price, const char *status,
                   double filled_qty, double avg_fill_price, const char *broker_id,
                   uint64_t ts_ns, const char *raw_json);
void db_save_signal(int asset, const SignalLog *s, const char *strategy, const char *note);
void db_save_alert(const Alert *a);
void db_save_equity(const EquityPoint *e, double crypto_realized, double options_realized,
                    double crypto_unrealized, double options_unrealized, double fees,
                    double exposure, const char *meta_json);
void db_save_agent_run(const char *agent, const char *kind, const char *status,
                       uint64_t latency_us, const char *summary, const char *metrics_json);
void db_save_memory(const char *agent, const char *type, const char *content,
                    double importance, const char *tags_csv, const char *meta_json);
void db_save_reflection(const Reflection *r, const char *trigger,
                        const char *prompt_summary, const char *response_json, const char *error);
void db_save_policy(int asset, const Policy *p);
void db_backup_policies(void);
void db_save_agent_perf(const Agent *a);
void db_save_contract(int asset, const OptionContract *c);
void db_save_system_state(const char *key, const char *json);
void db_save_market_sample(int asset, const AssetInfo *ai, const StrategyState *st);

#endif
