#ifndef KESTREL_UTIL_H
#define KESTREL_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_clear(StrBuf *sb);
void sb_reserve(StrBuf *sb, size_t need);
void sb_appendn(StrBuf *sb, const char *s, size_t n);
void sb_append(StrBuf *sb, const char *s);
void sb_append_ch(StrBuf *sb, char c);
void sb_printf(StrBuf *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void sb_append_json_str(StrBuf *sb, const char *s);
void sb_append_json_strn(StrBuf *sb, const char *s, size_t n);
void sb_append_json_num(StrBuf *sb, double v);
void sb_append_json_bool(StrBuf *sb, int v);

uint64_t now_ns(void);
uint64_t mono_ns(void);
double now_sec(void);
void sleep_ms(int ms);
double clampd(double v, double lo, double hi);
int clampi(int v, int lo, int hi);
void format_ts_iso(uint64_t ns, char *buf, size_t n);
void format_ts_local(uint64_t ns, char *buf, size_t n);
uint64_t parse_iso8601(const char *s);
void gen_uid(char *buf, size_t n, const char *prefix);
size_t base64_encode(const unsigned char *in, size_t len, char *out, size_t out_cap);
void hex_encode(const unsigned char *in, size_t len, char *out, size_t out_cap);
int constant_str_eq(const char *a, const char *b);

void log_set_level(int level);
int log_get_level(void);
void log_msg(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOG_DEBUG 0
#define LOG_INFO  1
#define LOG_WARN  2
#define LOG_ERROR 3

#define LOGD(...) log_msg(LOG_DEBUG, __VA_ARGS__)
#define LOGI(...) log_msg(LOG_INFO, __VA_ARGS__)
#define LOGW(...) log_msg(LOG_WARN, __VA_ARGS__)
#define LOGE(...) log_msg(LOG_ERROR, __VA_ARGS__)

#endif
