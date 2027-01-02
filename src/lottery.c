#include "lottery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

/* ------------------------------------------------------------------ */
/* Shared result metadata                                              */
/* ------------------------------------------------------------------ */

static void lottery_base(LotteryResult *r, const char *id, const char *name,
                         const char *alg, const char *days, const char *special,
                         int mmin, int mmax, int smin, int smax,
                         long long outcomes, double cost, double breakeven) {
    memset(r, 0, sizeof(*r));
    snprintf(r->id, sizeof(r->id), "%s", id);
    snprintf(r->name, sizeof(r->name), "%s", name);
    snprintf(r->algorithm, sizeof(r->algorithm), "%s", alg);
    snprintf(r->draw_days, sizeof(r->draw_days), "%s", days);
    snprintf(r->special_name, sizeof(r->special_name), "%s", special);
    r->main_min = mmin; r->main_max = mmax;
    r->special_min = smin; r->special_max = smax;
    r->outcomes = outcomes;
    r->ticket_cost = cost;
    r->break_even_jackpot = breakeven;
}

const char *lottery_disclaimer(void) {
    return "Lottery draws are independent uniform random events. No algorithm can make any combination "
           "more likely than 1/N; every line has exactly the same jackpot probability. These algorithms "
           "optimize coverage structure, popularity-share exposure and EV composition only, never win "
           "probability. Play responsibly.";
}

/* ------------------------------------------------------------------ */
/* Date helpers (local calendar; schedule cutoffs approximate PT/ET)  */
/* ------------------------------------------------------------------ */

static void next_draw_date(int wd1, int wd2, int wd3, int cutoff_hour, char out[16]) {
    time_t now = time(NULL);
    struct tm tm;
    for (int off = 0; off < 8; off++) {
        time_t t = now + (time_t)off * 86400;
        localtime_r(&t, &tm);
        int wd = tm.tm_wday;
        if (wd != wd1 && wd != wd2 && (wd3 < 0 || wd != wd3)) continue;
        if (off == 0 && tm.tm_hour >= cutoff_hour) continue;
        strftime(out, 16, "%Y-%m-%d", &tm);
        return;
    }
    time_t t = now + 86400;
    localtime_r(&t, &tm);
    strftime(out, 16, "%Y-%m-%d", &tm);
}

static int date_to_yyyymmdd(const char *date) {
    int y = 0, m = 0, d = 0;
    if (sscanf(date, "%d-%d-%d", &y, &m, &d) != 3) return 0;
    return y * 10000 + m * 100 + d;
}

/* ------------------------------------------------------------------ */
/* Mega Millions: GreedyMaxCover4-H                                    */
/* ------------------------------------------------------------------ */

typedef struct { unsigned char v[5]; } FiveComb;

static uint32_t key4(int a, int b, int c, int d) {
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
}

#define MM_HASH_SIZE 4096
typedef struct {
    uint32_t key[MM_HASH_SIZE];
} U32Set;

static uint32_t u32_hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static int u32_add(U32Set *s, uint32_t k) {
    if (k == 0) k = 1;
    uint32_t i = u32_hash(k) & (MM_HASH_SIZE - 1);
    for (int n = 0; n < MM_HASH_SIZE; n++) {
        if (s->key[i] == 0) { s->key[i] = k; return 1; }
        if (s->key[i] == k) return 0;
        i = (i + 1) & (MM_HASH_SIZE - 1);
    }
    return 0;
}

static int u32_has(const U32Set *s, uint32_t k) {
    if (k == 0) k = 1;
    uint32_t i = u32_hash(k) & (MM_HASH_SIZE - 1);
    for (int n = 0; n < MM_HASH_SIZE; n++) {
        if (s->key[i] == 0) return 0;
        if (s->key[i] == k) return 1;
        i = (i + 1) & (MM_HASH_SIZE - 1);
    }
    return 0;
}

static void mm_four_keys(const unsigned char v[5], uint32_t out[5]) {
    /* five 4-subsets: omit each index in turn */
    for (int omit = 0; omit < 5; omit++) {
        int x[4], n = 0;
        for (int i = 0; i < 5; i++) if (i != omit) x[n++] = v[i];
        out[omit] = key4(x[0], x[1], x[2], x[3]);
    }
}

static void lottery_build_mega(LotteryResult *r, const char *draw_date) {
    lottery_base(r, "mega_millions", "Mega Millions",
                 "GreedyMaxCover4-H", "Tue & Fri · 11:00 PM ET", "Mega Ball",
                 1, 70, 1, 24, 290472336LL, 5.0, 1452361680.0);
    snprintf(r->draw_date, sizeof(r->draw_date), "%s", draw_date);

    /* Candidate set: 5-subsets of H={32..70}, no two consecutive, span >= 30. */
    FiveComb *cands = NULL;
    int nc = 0, cap = 0;
    for (int a = 32; a <= 70; a++) {
        for (int b = a + 2; b <= 70; b++) {
            for (int c = b + 2; c <= 70; c++) {
                for (int d = c + 2; d <= 70; d++) {
                    for (int e = d + 2; e <= 70; e++) {
                        if (e - a < 30) continue;
                        if (nc >= cap) {
                            cap = cap ? cap * 2 : 4096;
                            FiveComb *tmp = realloc(cands, (size_t)cap * sizeof(*cands));
                            if (!tmp) { free(cands); return; }
                            cands = tmp;
                        }
                        cands[nc].v[0] = (unsigned char)a;
                        cands[nc].v[1] = (unsigned char)b;
                        cands[nc].v[2] = (unsigned char)c;
                        cands[nc].v[3] = (unsigned char)d;
                        cands[nc].v[4] = (unsigned char)e;
                        nc++;
                    }
                }
            }
        }
    }
    if (!cands) return;

    unsigned char chosen[10][5];
    int nchosen = 0;
    unsigned char *used = calloc((size_t)nc, 1);
    if (!used) { free(cands); return; }
    U32Set covered;
    memset(&covered, 0, sizeof(covered));

    for (int step = 0; step < 10; step++) {
        int best = -1, best_gain = -1, best_overlap = 1 << 30;
        for (int i = 0; i < nc; i++) {
            if (used[i]) continue;
            uint32_t q[5];
            mm_four_keys(cands[i].v, q);
            int gain = 0;
            for (int j = 0; j < 5; j++) if (!u32_has(&covered, q[j])) gain++;
            if (gain < best_gain) continue;
            int overlap = 0;
            for (int t = 0; t < nchosen; t++) {
                for (int x = 0; x < 5; x++) {
                    for (int y = 0; y < 5; y++)
                        if (cands[i].v[x] == chosen[t][y]) overlap++;
                }
            }
            if (gain > best_gain || (gain == best_gain && overlap < best_overlap)) {
                best_gain = gain;
                best_overlap = overlap;
                best = i;
            }
        }
        if (best < 0) break;
        used[best] = 1;
        memcpy(chosen[nchosen], cands[best].v, 5);
        uint32_t q[5];
        mm_four_keys(chosen[nchosen], q);
        for (int j = 0; j < 5; j++) u32_add(&covered, q[j]);
        nchosen++;
    }
    free(used);
    free(cands);

    r->n_lines = nchosen;
    for (int i = 0; i < nchosen; i++) {
        for (int j = 0; j < 5; j++) r->lines[i].mains[j] = chosen[i][j];
        r->lines[i].special = 13 + ((7 * i + 5) % 12);
        r->lines[i].index = i;
    }
}

/* ------------------------------------------------------------------ */
/* Powerball: modular Kronecker sequence over Z/69 x Z/26             */
/* ------------------------------------------------------------------ */

static int pb_has_dup(const int m[5]) {
    for (int i = 0; i < 5; i++)
        for (int j = i + 1; j < 5; j++)
            if (m[i] == m[j]) return 1;
    return 0;
}

static void pb_sort(int m[5]) {
    for (int i = 0; i < 5; i++)
        for (int j = i + 1; j < 5; j++)
            if (m[j] < m[i]) { int tmp = m[i]; m[i] = m[j]; m[j] = tmp; }
}

static void lottery_build_powerball(LotteryResult *r, int k_start, const char *draw_date) {
    lottery_base(r, "powerball", "Powerball",
                 "Modular Kronecker Sequence Z/69 × Z/26", "Mon, Wed & Sat · 10:59 PM ET", "Powerball",
                 1, 69, 1, 26, 292201338LL, 2.0, 584402676.0);
    snprintf(r->draw_date, sizeof(r->draw_date), "%s", draw_date);

    static const int mult[5] = {17, 29, 41, 53, 61};
    static const int off[5] = {3, 11, 7, 19, 13};
    static const int recent[6] = {27, 40, 52, 65, 66, 3};
    int n = 0;
    long long k = k_start;
    for (long long step = 0; step < 200000 && n < 10; step++, k++) {
        int m[5];
        for (int j = 0; j < 5; j++) m[j] = 1 + (int)((k * mult[j] + off[j]) % 69);
        int special = 1 + (int)((11 * k + 5) % 26);
        pb_sort(m);
        if (pb_has_dup(m)) continue;
        int high = 0;
        for (int j = 0; j < 5; j++) if (m[j] >= 32) high++;
        if (high < 3) continue;
        int ap = 1;
        int diff = m[1] - m[0];
        for (int j = 2; j < 5; j++) if (m[j] - m[j - 1] != diff) ap = 0;
        if (ap) continue;
        int sum = m[0] + m[1] + m[2] + m[3] + m[4];
        if (sum < 120 || sum > 240) continue;
        if (special < 14) continue;
        int same_recent = (special == recent[5]);
        for (int j = 0; j < 5 && same_recent; j++) if (m[j] != recent[j]) same_recent = 0;
        if (same_recent) continue;
        int dup = 0;
        for (int i = 0; i < n && !dup; i++) {
            if (r->lines[i].special != special) continue;
            int all = 1;
            for (int j = 0; j < 5; j++) if (r->lines[i].mains[j] != m[j]) all = 0;
            if (all) dup = 1;
        }
        if (dup) continue;
        for (int j = 0; j < 5; j++) r->lines[n].mains[j] = m[j];
        r->lines[n].special = special;
        r->lines[n].index = (int)k;
        n++;
    }
    r->n_lines = n;
}

/* ------------------------------------------------------------------ */
/* SuperLotto Plus: wheel-first greedy C(10,5,4) covering design       */
/* ------------------------------------------------------------------ */

static void lottery_build_superlotto(LotteryResult *r, const char *draw_date) {
    lottery_base(r, "superlotto_plus", "SuperLotto Plus",
                 "Wheel-first greedy C(10,5,4)", "Wed & Sat · ~7:45 PM PT", "Mega",
                 1, 47, 1, 27, 41416353LL, 1.0, 41416353.0);
    snprintf(r->draw_date, sizeof(r->draw_date), "%s", draw_date);

    static const int pool[10] = {36, 37, 38, 39, 41, 42, 43, 44, 46, 47};
    FiveComb tickets[252];
    int nt = 0;
    for (int a = 0; a < 10; a++)
        for (int b = a + 1; b < 10; b++)
            for (int c = b + 1; c < 10; c++)
                for (int d = c + 1; d < 10; d++)
                    for (int e = d + 1; e < 10; e++) {
                        tickets[nt].v[0] = (unsigned char)pool[a];
                        tickets[nt].v[1] = (unsigned char)pool[b];
                        tickets[nt].v[2] = (unsigned char)pool[c];
                        tickets[nt].v[3] = (unsigned char)pool[d];
                        tickets[nt].v[4] = (unsigned char)pool[e];
                        nt++;
                    }

    /* All 4-subsets of the pool (210). */
    uint32_t quad_keys[210];
    int nq = 0;
    for (int a = 0; a < 10; a++)
        for (int b = a + 1; b < 10; b++)
            for (int c = b + 1; c < 10; c++)
                for (int d = c + 1; d < 10; d++)
                    quad_keys[nq++] = key4(pool[a], pool[b], pool[c], pool[d]);
    if (nq != 210) return;

    int cover[252][5];
    for (int t = 0; t < nt; t++) {
        uint32_t keys[5];
        mm_four_keys(tickets[t].v, keys);
        for (int j = 0; j < 5; j++) {
            cover[t][j] = -1;
            for (int q = 0; q < nq; q++) if (quad_keys[q] == keys[j]) { cover[t][j] = q; break; }
        }
    }
    unsigned char covered[210];
    memset(covered, 0, sizeof(covered));
    unsigned char selected[252];
    memset(selected, 0, sizeof(selected));
    int covered_count = 0, nchosen = 0;
    while (covered_count < nq && nchosen < LOTTERY_MAX_LINES) {
        int best = -1, best_gain = -1;
        for (int t = 0; t < nt; t++) {
            if (selected[t]) continue;
            int gain = 0;
            for (int j = 0; j < 5; j++) if (cover[t][j] >= 0 && !covered[cover[t][j]]) gain++;
            if (gain > best_gain) { best_gain = gain; best = t; }
        }
        if (best < 0 || best_gain <= 0) break;
        selected[best] = 1;
        for (int j = 0; j < 5; j++) {
            int q = cover[best][j];
            if (q >= 0 && !covered[q]) { covered[q] = 1; covered_count++; }
        }
        for (int j = 0; j < 5; j++) r->lines[nchosen].mains[j] = tickets[best].v[j];
        r->lines[nchosen].special = 14 + (nchosen % 14);
        r->lines[nchosen].index = nchosen;
        nchosen++;
    }
    r->n_lines = nchosen;
}

/* ------------------------------------------------------------------ */
/* Public API / cache                                                  */
/* ------------------------------------------------------------------ */

void lottery_predict_for_dates(int pb_yyyymmdd, const char *pb_draw_date,
                               const char *mm_draw_date, const char *sl_draw_date,
                               LotteryResult out[LOTTERY_GAMES]) {
    lottery_build_mega(&out[0], mm_draw_date ? mm_draw_date : "");
    lottery_build_powerball(&out[1], pb_yyyymmdd, pb_draw_date ? pb_draw_date : "");
    lottery_build_superlotto(&out[2], sl_draw_date ? sl_draw_date : "");
}

void lottery_predict_all(LotteryResult out[LOTTERY_GAMES]) {
    char mm_date[16], pb_date[16], sl_date[16];
    next_draw_date(2, 5, -1, 20, mm_date);
    next_draw_date(1, 3, 6, 20, pb_date);
    next_draw_date(3, 6, -1, 19, sl_date);
    int pb_k = date_to_yyyymmdd(pb_date);
    lottery_predict_for_dates(pb_k, pb_date, mm_date, sl_date, out);
}

static LotteryResult g_cached[LOTTERY_GAMES];
static pthread_once_t g_lottery_once = PTHREAD_ONCE_INIT;
static void lottery_cache_init(void) { lottery_predict_all(g_cached); }
const LotteryResult *lottery_results_cached(void) {
    pthread_once(&g_lottery_once, lottery_cache_init);
    return g_cached;
}

/* ------------------------------------------------------------------ */
/* Self-test (reference outputs from the provided analysis package)    */
/* ------------------------------------------------------------------ */

static int expected_mains(const LotteryResult *r, int i, const int exp[5]) {
    if (i < 0 || i >= r->n_lines) return 0;
    for (int j = 0; j < 5; j++) if (r->lines[i].mains[j] != exp[j]) return 0;
    return 1;
}

int lottery_selftest(void) {
    int fails = 0;
    LotteryResult res[3];
    lottery_predict_for_dates(20261228, "2026-12-28", "2026-12-29", "2026-12-30", res);

    LotteryResult *mm = &res[0];
    const int mm1[5] = {32, 34, 36, 38, 62};
    const int mm10[5] = {38, 40, 42, 60, 68};
    if (mm->n_lines != 10) { printf("lottery[FAIL] MM lines=%d\n", mm->n_lines); fails++; }
    if (!expected_mains(mm, 0, mm1) || mm->lines[0].special != 18) { printf("lottery[FAIL] MM first line\n"); fails++; }
    if (!expected_mains(mm, 9, mm10) || mm->lines[9].special != 21) { printf("lottery[FAIL] MM last line\n"); fails++; }
    for (int i = 0; i < mm->n_lines; i++) {
        if (mm->lines[i].mains[0] < 32) { fails++; printf("lottery[FAIL] MM mains range line %d\n", i); }
        for (int j = 1; j < 5; j++)
            if (mm->lines[i].mains[j] - mm->lines[i].mains[j - 1] < 2) { fails++; printf("lottery[FAIL] MM consecutive line %d\n", i); }
        if (mm->lines[i].mains[4] - mm->lines[i].mains[0] < 30) { fails++; printf("lottery[FAIL] MM span line %d\n", i); }
        if (mm->lines[i].special < 13) { fails++; printf("lottery[FAIL] MM special line %d\n", i); }
    }
    /* Verify all 50 4-subsets are distinct. */
    {
        U32Set s;
        memset(&s, 0, sizeof(s));
        int distinct = 0;
        for (int i = 0; i < mm->n_lines; i++) {
            unsigned char b[5];
            for (int j = 0; j < 5; j++) b[j] = (unsigned char)mm->lines[i].mains[j];
            uint32_t q[5];
            mm_four_keys(b, q);
            for (int j = 0; j < 5; j++) if (u32_add(&s, q[j])) distinct++;
        }
        if (distinct != 50) { printf("lottery[FAIL] MM distinct 4-subsets=%d\n", distinct); fails++; }
    }

    LotteryResult *pb = &res[1];
    const int pb1[5] = {2, 32, 33, 52, 56};
    const int pb10[5] = {12, 25, 41, 42, 67};
    if (pb->n_lines != 10) { printf("lottery[FAIL] PB lines=%d\n", pb->n_lines); fails++; }
    if (!expected_mains(pb, 0, pb1) || pb->lines[0].special != 26 || pb->lines[0].index != 20261244) {
        printf("lottery[FAIL] PB first line\n"); fails++;
    }
    if (!expected_mains(pb, 9, pb10) || pb->lines[9].special != 16 || pb->lines[9].index != 20261288) {
        printf("lottery[FAIL] PB last line\n"); fails++;
    }
    for (int i = 0; i < pb->n_lines; i++) {
        int high = 0, sum = 0;
        for (int j = 0; j < 5; j++) { if (pb->lines[i].mains[j] >= 32) high++; sum += pb->lines[i].mains[j]; }
        if (high < 3 || sum < 120 || sum > 240 || pb->lines[i].special < 14) {
            printf("lottery[FAIL] PB filter line %d\n", i); fails++;
        }
    }

    LotteryResult *sl = &res[2];
    const int sl1[5] = {36, 37, 38, 39, 41};
    const int sl53[5] = {36, 38, 44, 46, 47};
    if (sl->n_lines != 53) { printf("lottery[FAIL] SL lines=%d\n", sl->n_lines); fails++; }
    if (!expected_mains(sl, 0, sl1) || sl->lines[0].special != 14) { printf("lottery[FAIL] SL first line\n"); fails++; }
    if (!expected_mains(sl, 52, sl53) || sl->lines[52].special != 24) { printf("lottery[FAIL] SL last line\n"); fails++; }

    return fails;
}
