#ifndef KESTREL_AI_H
#define KESTREL_AI_H

#include "types.h"

void ai_start(Engine *G);
void ai_stop(void);
/* Queue a reflection run for "ai-DEEPSEEK-STRATEGIST" or "ai-DEEPSEEK-RISK". Returns 0 if queued. */
int ai_request_reflection(Engine *G, const char *agent_name, const char *trigger);

#endif
