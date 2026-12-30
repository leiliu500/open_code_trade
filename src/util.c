#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <math.h>
#include <fcntl.h>

static int g_log_level = LOG_INFO;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;

void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_clear(StrBuf *sb) {
    if (sb->data) sb->data[0] = '\0';
    sb->len = 0;
}

void sb_reserve(StrBuf *sb, size_t need) {
    if (sb->len + need + 1 <= sb->cap) return;
    size_t nc = sb->cap ? sb->cap * 2 : 256;
    while (nc < sb->len + need + 1) nc *= 2;
    char *p = realloc(sb->data, nc);
    if (!p) {
        fprintf(stderr, "fatal: out of memory\n");
        abort();
    }
    sb->data = p;
    sb->cap = nc;
}

void sb_appendn(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_append(StrBuf *sb, const char *s) {
    if (!s) s = "";
    sb_appendn(sb, s, strlen(s));
}

void sb_append_ch(StrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    sb_reserve(sb, (size_t)n);
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)n;
}

void sb_append_json_strn(StrBuf *sb, const char *s, size_t n) {
    if (!s) { sb_append(sb, "null"); return; }
    sb_append_ch(sb, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': sb_append(sb, "\\\""); break;
            case '\\': sb_append(sb, "\\\\"); break;
            case '\b': sb_append(sb, "\\b"); break;
            case '\f': sb_append(sb, "\\f"); break;
            case '\n': sb_append(sb, "\\n"); break;
            case '\r': sb_append(sb, "\\r"); break;
            case '\t': sb_append(sb, "\\t"); break;
            default:
                if (c < 0x20) sb_printf(sb, "\\u%04x", c);
                else if (c >= 0x80) {
                    /* Pass UTF-8 through; sanitise malformed bytes. */
                    if ((c & 0xE0) == 0xC0 && i + 1 < n && ((unsigned char)s[i+1] & 0xC0) == 0x80) {
                        sb_appendn(sb, s + i, 2); i += 1;
                    } else if ((c & 0xF0) == 0xE0 && i + 2 < n &&
                               ((unsigned char)s[i+1] & 0xC0) == 0x80 && ((unsigned char)s[i+2] & 0xC0) == 0x80) {
                        sb_appendn(sb, s + i, 3); i += 2;
                    } else if ((c & 0xF8) == 0xF0 && i + 3 < n &&
                               ((unsigned char)s[i+1] & 0xC0) == 0x80 && ((unsigned char)s[i+2] & 0xC0) == 0x80 && ((unsigned char)s[i+3] & 0xC0) == 0x80) {
                        sb_appendn(sb, s + i, 4); i += 3;
                    } else {
                        sb_append(sb, "?");
                    }
                } else {
                    sb_append_ch(sb, (char)c);
                }
        }
    }
    sb_append_ch(sb, '"');
}

void sb_append_json_str(StrBuf *sb, const char *s) {
    if (!s) { sb_append(sb, "null"); return; }
    sb_append_json_strn(sb, s, strlen(s));
}

void sb_append_json_num(StrBuf *sb, double v) {
    if (!isfinite(v)) { sb_append(sb, "0"); return; }
    if (fabs(v) < 1e-12) { sb_append(sb, "0"); return; }
    sb_printf(sb, "%.10g", v);
}

void sb_append_json_bool(StrBuf *sb, int v) {
    sb_append(sb, v ? "true" : "false");
}

uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

double now_sec(void) {
    return (double)now_ns() / 1e9;
}

void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

double clampd(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int clampi(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void format_ts_iso(uint64_t ns, char *buf, size_t n) {
    time_t sec = (time_t)(ns / 1000000000ULL);
    long ms = (long)((ns % 1000000000ULL) / 1000000ULL);
    struct tm tm;
    gmtime_r(&sec, &tm);
    snprintf(buf, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
}

void format_ts_local(uint64_t ns, char *buf, size_t n) {
    time_t sec = (time_t)(ns / 1000000000ULL);
    struct tm tm;
    localtime_r(&sec, &tm);
    strftime(buf, n, "%Y-%m-%d %H:%M:%S", &tm);
}

uint64_t parse_iso8601(const char *s) {
    if (!s) return 0;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    int n = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d%n", &y, &mo, &d, &h, &mi, &se, &n) < 6) return 0;
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = se;
    time_t t = timegm(&tm);
    long frac_ns = 0;
    const char *p = s + n;
    if (*p == '.') {
        p++;
        long mul = 100000000L;
        while (*p >= '0' && *p <= '9' && mul > 0) {
            frac_ns += (*p - '0') * mul;
            mul /= 10;
            p++;
        }
    }
    long offset = 0;
    if (*p == '+' || *p == '-') {
        int sign = (*p == '-') ? -1 : 1;
        int oh = 0, om = 0;
        if (sscanf(p + 1, "%2d:%2d", &oh, &om) == 2) offset = sign * (oh * 3600 + om * 60);
    }
    return (uint64_t)(t - offset) * 1000000000ULL + (uint64_t)frac_ns;
}

static uint64_t g_uid_counter = 0;

void gen_uid(char *buf, size_t n, const char *prefix) {
    uint64_t c = __sync_add_and_fetch(&g_uid_counter, 1);
    uint64_t t = now_ns();
    snprintf(buf, n, "%s-%llx-%06llx", prefix ? prefix : "id",
             (unsigned long long)(t & 0xFFFFFFFFFFULL), (unsigned long long)c);
}

size_t base64_encode(const unsigned char *in, size_t len, char *out, size_t out_cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned int v = (unsigned int)in[i] << 16;
        if (i + 1 < len) v |= (unsigned int)in[i + 1] << 8;
        if (i + 2 < len) v |= in[i + 2];
        char c0 = tbl[(v >> 18) & 63];
        char c1 = tbl[(v >> 12) & 63];
        char c2 = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        char c3 = (i + 2 < len) ? tbl[v & 63] : '=';
        if (o + 4 >= out_cap) break;
        out[o++] = c0; out[o++] = c1; out[o++] = c2; out[o++] = c3;
    }
    if (out_cap) out[o < out_cap ? o : out_cap - 1] = '\0';
    return o;
}

void hex_encode(const unsigned char *in, size_t len, char *out, size_t out_cap) {
    static const char hex[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < len && o + 3 <= out_cap; i++) {
        out[o++] = hex[in[i] >> 4];
        out[o++] = hex[in[i] & 15];
    }
    if (out_cap) out[o < out_cap ? o : out_cap - 1] = '\0';
}

int constant_str_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb) return 0;
    unsigned char d = 0;
    for (size_t i = 0; i < la; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

void log_set_level(int level) { g_log_level = level; }
int log_get_level(void) { return g_log_level; }

void log_msg(int level, const char *fmt, ...) {
    if (level < g_log_level) return;
    static const char *names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    if (level < 0 || level > 3) level = LOG_INFO;
    char ts[48];
    format_ts_iso(now_ns(), ts, sizeof(ts));
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    fprintf(stderr, "%s %-5s %s\n", ts, names[level], msg);
    fflush(stderr);
    pthread_mutex_unlock(&g_log_mu);
}
