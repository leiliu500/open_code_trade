#ifndef KESTREL_JSON_H
#define KESTREL_JSON_H

#include <stddef.h>

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} JType;

typedef struct {
    JType type;
    int first;      /* first child index, -1 if none */
    int next;       /* next sibling index, -1 if none */
    int count;      /* child count for arrays/objects */
    const char *key; /* member key for object values */
    int key_len;
    const char *str; /* string value */
    int str_len;
    double num;
    int boolean;
} JNode;

typedef struct {
    JNode *nodes;
    int cap;
    int n;
    int root;
    int err_pos;
    char err[128];
} JDOM;

/* In-place JSON parser. buf is modified (strings unescaped and NUL terminated). */
int jdom_parse_json(JDOM *d, JNode *pool, int cap, char *buf, int len);
/* MessagePack decoder into the same DOM node structure. Pointers reference buf. */
int jdom_parse_msgpack(JDOM *d, JNode *pool, int cap, const unsigned char *buf, size_t len);

const JNode *jget(const JDOM *d, const JNode *obj, const char *key);
const JNode *jidx(const JDOM *d, const JNode *node, int idx);
int jlen(const JNode *node);
double jnum(const JNode *node, double def);
int jbool(const JNode *node, int def);
int jstr_copy(const JNode *node, char *out, size_t out_cap);
const char *jstr_ptr(const JNode *node); /* only NUL-safe for JSON DOM strings */

/* MessagePack encoder helpers */
typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} MpBuf;

void mpbuf_init(MpBuf *b);
void mpbuf_free(MpBuf *b);
void mpbuf_map(MpBuf *b, int count);
void mpbuf_array(MpBuf *b, int count);
void mpbuf_str(MpBuf *b, const char *s);
void mpbuf_strn(MpBuf *b, const char *s, size_t n);

#endif
