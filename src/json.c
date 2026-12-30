#include "json.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* JSON DOM parser                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    JDOM *d;
    char *s;
    int len;
    int pos;
    int depth;
    const char *fail;
} JParser;

static int jnew(JDOM *d, JType type) {
    if (d->n >= d->cap) return -1;
    int i = d->n++;
    JNode *n = &d->nodes[i];
    memset(n, 0, sizeof(*n));
    n->type = type;
    n->first = -1;
    n->next = -1;
    return i;
}

static void jfail(JParser *p, const char *msg) {
    if (!p->fail) {
        p->fail = msg;
        p->d->err_pos = p->pos;
        snprintf(p->d->err, sizeof(p->d->err), "%s at %d", msg, p->pos);
    }
}

static void jskip(JParser *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parses a JSON string starting at opening quote. Returns 0 on success. */
static int jparse_string_raw(JParser *p, const char **out, int *out_len) {
    if (p->pos >= p->len || p->s[p->pos] != '"') { jfail(p, "expected string"); return -1; }
    p->pos++;
    int start = p->pos;
    int w = p->pos;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos];
        if (c == '"') {
            p->pos++;
            p->s[w] = '\0';
            *out = p->s + start;
            *out_len = w - start;
            return 0;
        }
        if (c == '\\') {
            p->pos++;
            if (p->pos >= p->len) { jfail(p, "unterminated escape"); return -1; }
            char e = p->s[p->pos++];
            switch (e) {
                case '"': p->s[w++] = '"'; break;
                case '\\': p->s[w++] = '\\'; break;
                case '/': p->s[w++] = '/'; break;
                case 'b': p->s[w++] = '\b'; break;
                case 'f': p->s[w++] = '\f'; break;
                case 'n': p->s[w++] = '\n'; break;
                case 'r': p->s[w++] = '\r'; break;
                case 't': p->s[w++] = '\t'; break;
                case 'u': {
                    if (p->pos + 4 > p->len) { jfail(p, "bad unicode escape"); return -1; }
                    unsigned int cp = 0;
                    for (int i = 0; i < 4; i++) {
                        int h = hexval(p->s[p->pos + i]);
                        if (h < 0) { jfail(p, "bad unicode hex"); return -1; }
                        cp = (cp << 4) | (unsigned int)h;
                    }
                    p->pos += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (p->pos + 6 <= p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                            unsigned int lo = 0;
                            for (int i = 0; i < 4; i++) {
                                int h = hexval(p->s[p->pos + 2 + i]);
                                if (h < 0) { lo = 0xFFFF; break; }
                                lo = (lo << 4) | (unsigned int)h;
                            }
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                p->pos += 6;
                            }
                        }
                    }
                    if (cp < 0x80) {
                        p->s[w++] = (char)cp;
                    } else if (cp < 0x800) {
                        p->s[w++] = (char)(0xC0 | (cp >> 6));
                        p->s[w++] = (char)(0x80 | (cp & 0x3F));
                    } else if (cp < 0x10000) {
                        p->s[w++] = (char)(0xE0 | (cp >> 12));
                        p->s[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        p->s[w++] = (char)(0x80 | (cp & 0x3F));
                    } else {
                        p->s[w++] = (char)(0xF0 | (cp >> 18));
                        p->s[w++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                        p->s[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        p->s[w++] = (char)(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default: jfail(p, "invalid escape"); return -1;
            }
        } else {
            if (c < 0x20) { jfail(p, "control character in string"); return -1; }
            p->s[w++] = (char)c;
            p->pos++;
        }
    }
    jfail(p, "unterminated string");
    return -1;
}

static int jparse_value(JParser *p);

static int jparse_number(JParser *p, int idx) {
    int start = p->pos;
    if (p->pos < p->len && (p->s[p->pos] == '-' || p->s[p->pos] == '+')) p->pos++;
    while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->s[p->pos] == '-' || p->s[p->pos] == '+')) p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    int n = p->pos - start;
    if (n <= 0 || n >= 96) { jfail(p, "bad number"); return -1; }
    char tmp[96];
    memcpy(tmp, p->s + start, (size_t)n);
    tmp[n] = '\0';
    char *end = NULL;
    double v = strtod(tmp, &end);
    if (!end || *end) { jfail(p, "bad number syntax"); return -1; }
    p->d->nodes[idx].type = J_NUM;
    p->d->nodes[idx].num = v;
    return 0;
}

static int jparse_value(JParser *p) {
    jskip(p);
    if (p->pos >= p->len) { jfail(p, "unexpected end"); return -1; }
    if (++p->depth > 48) { jfail(p, "nesting too deep"); return -1; }
    char c = p->s[p->pos];
    int idx = -1;
    if (c == '{') {
        idx = jnew(p->d, J_OBJ);
        if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        p->pos++;
        jskip(p);
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; p->depth--; return idx; }
        int last = -1;
        for (;;) {
            jskip(p);
            const char *key = NULL; int key_len = 0;
            if (jparse_string_raw(p, &key, &key_len) != 0) return -1;
            jskip(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { jfail(p, "expected ':'"); return -1; }
            p->pos++;
            int child = jparse_value(p);
            if (child < 0) return -1;
            p->d->nodes[child].key = key;
            p->d->nodes[child].key_len = key_len;
            if (last < 0) p->d->nodes[idx].first = child;
            else p->d->nodes[last].next = child;
            last = child;
            p->d->nodes[idx].count++;
            jskip(p);
            if (p->pos >= p->len) { jfail(p, "unterminated object"); return -1; }
            if (p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->s[p->pos] == '}') { p->pos++; break; }
            jfail(p, "expected ',' or '}'");
            return -1;
        }
    } else if (c == '[') {
        idx = jnew(p->d, J_ARR);
        if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        p->pos++;
        jskip(p);
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; p->depth--; return idx; }
        int last = -1;
        for (;;) {
            int child = jparse_value(p);
            if (child < 0) return -1;
            if (last < 0) p->d->nodes[idx].first = child;
            else p->d->nodes[last].next = child;
            last = child;
            p->d->nodes[idx].count++;
            jskip(p);
            if (p->pos >= p->len) { jfail(p, "unterminated array"); return -1; }
            if (p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->s[p->pos] == ']') { p->pos++; break; }
            jfail(p, "expected ',' or ']'");
            return -1;
        }
    } else if (c == '"') {
        idx = jnew(p->d, J_STR);
        if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        const char *str = NULL; int slen = 0;
        if (jparse_string_raw(p, &str, &slen) != 0) return -1;
        p->d->nodes[idx].str = str;
        p->d->nodes[idx].str_len = slen;
    } else if (c == 't' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) {
        idx = jnew(p->d, J_BOOL); if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        p->d->nodes[idx].boolean = 1; p->pos += 4;
    } else if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) {
        idx = jnew(p->d, J_BOOL); if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        p->d->nodes[idx].boolean = 0; p->pos += 5;
    } else if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) {
        idx = jnew(p->d, J_NULL); if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        p->pos += 4;
    } else if (c == '-' || isdigit((unsigned char)c)) {
        idx = jnew(p->d, J_NUM); if (idx < 0) { jfail(p, "DOM node overflow"); return -1; }
        if (jparse_number(p, idx) != 0) return -1;
    } else {
        jfail(p, "unexpected token");
        return -1;
    }
    p->depth--;
    return idx;
}

int jdom_parse_json(JDOM *d, JNode *pool, int cap, char *buf, int len) {
    memset(d, 0, sizeof(*d));
    d->nodes = pool; d->cap = cap; d->root = -1;
    if (len < 0) len = buf ? (int)strlen(buf) : 0;
    JParser p = { .d = d, .s = buf, .len = len, .pos = 0, .depth = 0, .fail = NULL };
    int root = jparse_value(&p);
    if (root < 0) return -1;
    jskip(&p);
    if (p.pos != p.len) {
        jfail(&p, "trailing data");
        return -1;
    }
    d->root = root;
    return 0;
}

/* ------------------------------------------------------------------ */
/* MessagePack decoder                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    JDOM *d;
    const unsigned char *b;
    size_t len;
    size_t pos;
} MPParser;

static int mpneed(MPParser *p, size_t n) {
    if (p->pos + n > p->len) {
        snprintf(p->d->err, sizeof(p->d->err), "truncated msgpack at %zu", p->pos);
        return -1;
    }
    return 0;
}

static uint64_t mp_be(MPParser *p, int bytes) {
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) v = (v << 8) | p->b[p->pos++];
    return v;
}

static int mp_parse_value(MPParser *p, int depth);

static int mp_parse_str_node(MPParser *p, int *out_idx, size_t n) {
    if (mpneed(p, n) != 0) return -1;
    int idx = jnew(p->d, J_STR);
    if (idx < 0) { snprintf(p->d->err, sizeof(p->d->err), "msgpack DOM overflow"); return -1; }
    p->d->nodes[idx].str = (const char *)(p->b + p->pos);
    p->d->nodes[idx].str_len = (int)n;
    p->pos += n;
    *out_idx = idx;
    return 0;
}

static int mp_parse_value(MPParser *p, int depth) {
    if (depth > 32) { snprintf(p->d->err, sizeof(p->d->err), "msgpack nesting"); return -1; }
    if (mpneed(p, 1) != 0) return -1;
    unsigned char t = p->b[p->pos++];
    int idx = -1;
    size_t n = 0;
    if (t <= 0x7f) {
        idx = jnew(p->d, J_NUM); if (idx < 0) return -1;
        p->d->nodes[idx].num = (double)t;
        return idx;
    }
    if (t >= 0xe0) {
        idx = jnew(p->d, J_NUM); if (idx < 0) return -1;
        p->d->nodes[idx].num = (double)(int8_t)t;
        return idx;
    }
    if (t >= 0x80 && t <= 0x8f) goto map_fixed;
    if (t >= 0x90 && t <= 0x9f) goto arr_fixed;
    if (t >= 0xa0 && t <= 0xbf) {
        size_t n = t & 0x1f;
        if (mp_parse_str_node(p, &idx, n) != 0) return -1;
        return idx;
    }
    switch (t) {
        case 0xc0: idx = jnew(p->d, J_NULL); if (idx < 0) return -1; return idx;
        case 0xc2: idx = jnew(p->d, J_BOOL); if (idx < 0) return -1; p->d->nodes[idx].boolean = 0; return idx;
        case 0xc3: idx = jnew(p->d, J_BOOL); if (idx < 0) return -1; p->d->nodes[idx].boolean = 1; return idx;
        case 0xca: {
            if (mpneed(p, 4) != 0) return -1;
            uint32_t u = (uint32_t)mp_be(p, 4);
            float f; memcpy(&f, &u, 4);
            idx = jnew(p->d, J_NUM); if (idx < 0) return -1;
            p->d->nodes[idx].num = (double)f; return idx;
        }
        case 0xcb: {
            if (mpneed(p, 8) != 0) return -1;
            uint64_t u = mp_be(p, 8);
            double d; memcpy(&d, &u, 8);
            idx = jnew(p->d, J_NUM); if (idx < 0) return -1;
            p->d->nodes[idx].num = d; return idx;
        }
        case 0xcc: if (mpneed(p, 1) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = p->b[p->pos++]; return idx;
        case 0xcd: if (mpneed(p, 2) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)mp_be(p, 2); return idx;
        case 0xce: if (mpneed(p, 4) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)mp_be(p, 4); return idx;
        case 0xcf: if (mpneed(p, 8) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)mp_be(p, 8); return idx;
        case 0xd0: if (mpneed(p, 1) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)(int8_t)p->b[p->pos++]; return idx;
        case 0xd1: if (mpneed(p, 2) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)(int16_t)mp_be(p, 2); return idx;
        case 0xd2: if (mpneed(p, 4) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)(int32_t)mp_be(p, 4); return idx;
        case 0xd3: if (mpneed(p, 8) != 0) return -1; idx = jnew(p->d, J_NUM); if (idx < 0) return -1; p->d->nodes[idx].num = (double)(int64_t)mp_be(p, 8); return idx;
        case 0xd9: if (mpneed(p, 1) != 0) return -1; { size_t n = p->b[p->pos++]; if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xda: if (mpneed(p, 2) != 0) return -1; { size_t n = (size_t)mp_be(p, 2); if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xdb: if (mpneed(p, 4) != 0) return -1; { size_t n = (size_t)mp_be(p, 4); if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xc4: if (mpneed(p, 1) != 0) return -1; { size_t n = p->b[p->pos++]; if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xc5: if (mpneed(p, 2) != 0) return -1; { size_t n = (size_t)mp_be(p, 2); if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xc6: if (mpneed(p, 4) != 0) return -1; { size_t n = (size_t)mp_be(p, 4); if (mp_parse_str_node(p, &idx, n) != 0) return -1; return idx; }
        case 0xdc: if (mpneed(p, 2) != 0) return -1; n = (size_t)mp_be(p, 2); goto arr_with_n;
        case 0xdd: if (mpneed(p, 4) != 0) return -1; n = (size_t)mp_be(p, 4); goto arr_with_n;
        case 0xde: if (mpneed(p, 2) != 0) return -1; n = (size_t)mp_be(p, 2); goto map_with_n;
        case 0xdf: if (mpneed(p, 4) != 0) return -1; n = (size_t)mp_be(p, 4); goto map_with_n;
        case 0xd4: case 0xd5: case 0xd6: case 0xd7: case 0xd8: {
            static const size_t lens[] = {1, 2, 4, 8, 16};
            n = lens[t - 0xd4];
            if (mpneed(p, n + 1) != 0) return -1;
            p->pos += n + 1;
            idx = jnew(p->d, J_NULL); if (idx < 0) return -1;
            return idx;
        }
        default: break;
    }
    snprintf(p->d->err, sizeof(p->d->err), "unsupported msgpack byte 0x%02x at %zu", t, p->pos - 1);
    return -1;

map_fixed: { n = t & 0x0f; goto map_with_n; }
arr_fixed: { n = t & 0x0f; goto arr_with_n; }

arr_with_n: {
        idx = jnew(p->d, J_ARR);
        if (idx < 0) { snprintf(p->d->err, sizeof(p->d->err), "msgpack DOM overflow"); return -1; }
        int last = -1;
        for (size_t i = 0; i < n; i++) {
            int child = mp_parse_value(p, depth + 1);
            if (child < 0) return -1;
            if (last < 0) p->d->nodes[idx].first = child;
            else p->d->nodes[last].next = child;
            last = child;
        }
        p->d->nodes[idx].count = (int)n;
        return idx;
    }

map_with_n: {
        idx = jnew(p->d, J_OBJ);
        if (idx < 0) { snprintf(p->d->err, sizeof(p->d->err), "msgpack DOM overflow"); return -1; }
        int last = -1;
        for (size_t i = 0; i < n; i++) {
            int key = mp_parse_value(p, depth + 1);
            if (key < 0) return -1;
            int val = mp_parse_value(p, depth + 1);
            if (val < 0) return -1;
            if (p->d->nodes[key].type == J_STR) {
                p->d->nodes[val].key = p->d->nodes[key].str;
                p->d->nodes[val].key_len = p->d->nodes[key].str_len;
            }
            if (last < 0) p->d->nodes[idx].first = val;
            else p->d->nodes[last].next = val;
            last = val;
        }
        p->d->nodes[idx].count = (int)n;
        return idx;
    }
}

int jdom_parse_msgpack(JDOM *d, JNode *pool, int cap, const unsigned char *buf, size_t len) {
    memset(d, 0, sizeof(*d));
    d->nodes = pool; d->cap = cap; d->root = -1;
    MPParser p = { .d = d, .b = buf, .len = len, .pos = 0 };
    int root = mp_parse_value(&p, 0);
    if (root < 0) return -1;
    d->root = root;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Accessors                                                           */
/* ------------------------------------------------------------------ */

const JNode *jget(const JDOM *d, const JNode *obj, const char *key) {
    if (!obj || obj->type != J_OBJ || !key) return NULL;
    int kl = (int)strlen(key);
    for (int i = obj->first; i >= 0; i = d->nodes[i].next) {
        const JNode *n = &d->nodes[i];
        if (n->key && n->key_len == kl && memcmp(n->key, key, (size_t)kl) == 0) return n;
    }
    return NULL;
}

const JNode *jidx(const JDOM *d, const JNode *node, int idx) {
    if (!node || (node->type != J_ARR && node->type != J_OBJ)) return NULL;
    int i = 0;
    for (int c = node->first; c >= 0; c = d->nodes[c].next, i++) {
        if (i == idx) return &d->nodes[c];
    }
    return NULL;
}

int jlen(const JNode *node) {
    if (!node) return 0;
    if (node->type == J_ARR || node->type == J_OBJ) return node->count;
    return 0;
}

double jnum(const JNode *node, double def) {
    if (!node) return def;
    if (node->type == J_NUM) return node->num;
    if (node->type == J_BOOL) return node->boolean ? 1.0 : 0.0;
    if (node->type == J_STR && node->str && node->str_len > 0) {
        char tmp[64];
        size_t n = (size_t)node->str_len;
        if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
        memcpy(tmp, node->str, n);
        tmp[n] = '\0';
        char *end = NULL;
        double v = strtod(tmp, &end);
        if (end && end != tmp) {
            while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
            if (*end == '\0') return v;
        }
    }
    return def;
}

int jbool(const JNode *node, int def) {
    if (!node) return def;
    if (node->type == J_BOOL) return node->boolean;
    if (node->type == J_NUM) return node->num != 0;
    return def;
}

int jstr_copy(const JNode *node, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!node || node->type != J_STR || !node->str) return 0;
    int n = node->str_len;
    if (n < 0) n = 0;
    size_t c = (size_t)n < out_cap - 1 ? (size_t)n : out_cap - 1;
    memcpy(out, node->str, c);
    out[c] = '\0';
    return (int)c;
}

const char *jstr_ptr(const JNode *node) {
    if (!node || node->type != J_STR) return NULL;
    return node->str;
}

/* ------------------------------------------------------------------ */
/* MessagePack encoder                                                 */
/* ------------------------------------------------------------------ */

void mpbuf_init(MpBuf *b) {
    b->data = NULL; b->len = 0; b->cap = 0;
}

void mpbuf_free(MpBuf *b) {
    free(b->data);
    b->data = NULL; b->len = 0; b->cap = 0;
}

static void mpbuf_reserve(MpBuf *b, size_t need) {
    if (b->len + need <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 128;
    while (nc < b->len + need) nc *= 2;
    unsigned char *p = realloc(b->data, nc);
    if (!p) abort();
    b->data = p; b->cap = nc;
}

static void mpbuf_put(MpBuf *b, const unsigned char *d, size_t n) {
    mpbuf_reserve(b, n);
    memcpy(b->data + b->len, d, n);
    b->len += n;
}

static void mpbuf_u8(MpBuf *b, unsigned char v) { mpbuf_put(b, &v, 1); }

void mpbuf_map(MpBuf *b, int count) {
    if (count < 16) mpbuf_u8(b, (unsigned char)(0x80 | count));
    else { unsigned char h[3] = {0xde, (unsigned char)(count >> 8), (unsigned char)count}; mpbuf_put(b, h, 3); }
}

void mpbuf_array(MpBuf *b, int count) {
    if (count < 16) mpbuf_u8(b, (unsigned char)(0x90 | count));
    else { unsigned char h[3] = {0xdc, (unsigned char)(count >> 8), (unsigned char)count}; mpbuf_put(b, h, 3); }
}

void mpbuf_strn(MpBuf *b, const char *s, size_t n) {
    if (n < 32) mpbuf_u8(b, (unsigned char)(0xa0 | n));
    else if (n < 256) { mpbuf_u8(b, 0xd9); mpbuf_u8(b, (unsigned char)n); }
    else { unsigned char h[3] = {0xda, (unsigned char)(n >> 8), (unsigned char)n}; mpbuf_put(b, h, 3); }
    if (n) mpbuf_put(b, (const unsigned char *)s, n);
}

void mpbuf_str(MpBuf *b, const char *s) {
    if (!s) s = "";
    mpbuf_strn(b, s, strlen(s));
}
