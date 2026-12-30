#ifndef KESTREL_AGENTS_H
#define KESTREL_AGENTS_H

#include "types.h"

void agents_init(Engine *G);
void agents_seed_knowledge(Engine *G);
Agent *agent_find(Engine *G, const char *name);
Agent *agent_for_asset(Engine *G, int asset);
Agent *agent_ai_strategist(Engine *G);
Agent *agent_ai_risk(Engine *G);
void agent_memory_push(Engine *G, Agent *a, const char *kind, const char *content, double importance);
void agent_log_run(Engine *G, Agent *a, const char *kind, const char *status,
                   uint64_t latency_us, const char *summary);
void agent_record_latency(Agent *a, double us);
void agents_attribute_trade(Engine *G, int asset, const TradeRecord *t);
int agents_knowledge_context(Engine *G, int asset, const char *query, char *out, size_t cap);
const char *asset_key_name(int asset);
const char *asset_display_name(int asset);

#endif
