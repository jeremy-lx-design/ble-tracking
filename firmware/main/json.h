/*
 * Allocation-free JSON helpers.
 *
 * Writer: appends into a caller-provided buffer; any overflow sets `err` and
 * further output is dropped. Numbers are integers or fixed-point (no floats,
 * so newlib's dtoa, which allocates, is never pulled in).
 *
 * Reader: thin layer over jsmn tokens in a caller-provided array.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JSMN_HEADER
#include "third_party/jsmn/jsmn.h"

/* ---- writer ---- */

typedef struct jw {
    char   *buf;
    size_t  cap;
    size_t  len;
    bool    err;
    bool    comma;      /* a value was written at this level */
    bool    after_key;
} jw_t;

void jw_init(jw_t *w, char *buf, size_t cap);
void jw_obj(jw_t *w);
void jw_obj_end(jw_t *w);
void jw_arr(jw_t *w);
void jw_arr_end(jw_t *w);
void jw_key(jw_t *w, const char *k);
void jw_str(jw_t *w, const char *s);
void jw_int(jw_t *w, int64_t v);
void jw_bool(jw_t *w, bool v);
void jw_fixed(jw_t *w, int32_t v, int decimals);    /* v / 10^decimals */
void jw_hex(jw_t *w, const uint8_t *p, size_t n);   /* "0a1b..." */

static inline void jw_kstr(jw_t *w, const char *k, const char *v)  { jw_key(w, k); jw_str(w, v); }
static inline void jw_kint(jw_t *w, const char *k, int64_t v)      { jw_key(w, k); jw_int(w, v); }
static inline void jw_kbool(jw_t *w, const char *k, bool v)        { jw_key(w, k); jw_bool(w, v); }

/* Bytes still free (excluding the terminator). */
static inline size_t jw_room(const jw_t *w) { return w->err ? 0 : w->cap - w->len - 1; }

/* ---- reader ---- */

typedef struct {
    const char      *js;
    const jsmntok_t *t;
    int              n;     /* tokens parsed */
} jr_t;

/* Tokenize; returns false on malformed input or too many tokens. */
bool jr_parse(jr_t *r, const char *js, size_t len, jsmntok_t *toks, int max);

/* Index of the token after token i and all its children. */
int jr_skip(const jr_t *r, int i);

/* Value token for key in object token obj, or -1. */
int jr_find(const jr_t *r, int obj, const char *key);

bool jr_is_obj(const jr_t *r, int i);
bool jr_is_arr(const jr_t *r, int i);

/* Unescaped string into dst (NUL-terminated); false if not a string or too long. */
bool jr_str(const jr_t *r, int i, char *dst, size_t cap);

/* Integer (no fraction, no exponent). */
bool jr_int(const jr_t *r, int i, int32_t *out);

/* Decimal number scaled by 10^decimals, extra digits truncated. */
bool jr_fixed(const jr_t *r, int i, int decimals, int32_t *out);

bool jr_bool(const jr_t *r, int i, bool *out);

/* Non-negative 64-bit integer (e.g. epoch milliseconds). */
bool jr_u64(const jr_t *r, int i, uint64_t *out);
