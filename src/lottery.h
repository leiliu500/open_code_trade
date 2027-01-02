#ifndef KESTREL_LOTTERY_H
#define KESTREL_LOTTERY_H

#define LOTTERY_GAMES 3
#define LOTTERY_MAX_LINES 64

typedef struct {
    int mains[5];
    int special;
    int index; /* PB Kronecker index, otherwise sequence position */
} LotteryLine;

typedef struct {
    char id[24];
    char name[48];
    char algorithm[80];
    char draw_days[64];
    char draw_date[16];
    char special_name[24];
    int main_min, main_max, special_min, special_max;
    int n_lines;
    LotteryLine lines[LOTTERY_MAX_LINES];
    long long outcomes;
    double ticket_cost;
    double break_even_jackpot;
} LotteryResult;

/* Build the three deterministic prediction sets for the next scheduled draws
 * using the current local date. Results are cached by lottery_results_cached(). */
void lottery_predict_all(LotteryResult out[LOTTERY_GAMES]);

/* Deterministic test entry point with an explicit Powerball draw date. */
void lottery_predict_for_dates(int pb_yyyymmdd, const char *pb_draw_date,
                               const char *mm_draw_date, const char *sl_draw_date,
                               LotteryResult out[LOTTERY_GAMES]);

const LotteryResult *lottery_results_cached(void);
const char *lottery_disclaimer(void);

/* Self-test of deterministic outputs/properties; returns failures. */
int lottery_selftest(void);

#endif
