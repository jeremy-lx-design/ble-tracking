#define JSMN_STRICT
#include "third_party/jsmn/jsmn.h"  /* implementation */

#include "json.h"

#include <string.h>

#include "no_heap.h"

/* ------------------------------------------------------------------ */
/* Writer                                                              */

static void put(jw_t *w, const char *s, size_t n)
{
    if (w->err) {
        return;
    }
    if (n > w->cap - w->len - 1) {
        w->err = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

static void putc_(jw_t *w, char c)
{
    put(w, &c, 1);
}

static void pre_value(jw_t *w)
{
    if (w->after_key) {
        w->after_key = false;
    } else if (w->comma) {
        putc_(w, ',');
    }
}

void jw_init(jw_t *w, char *buf, size_t cap)
{
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap = cap;
    if (cap) {
        buf[0] = '\0';
    } else {
        w->err = true;
    }
}

void jw_obj(jw_t *w)      { pre_value(w); putc_(w, '{'); w->comma = false; }
void jw_obj_end(jw_t *w)  { putc_(w, '}'); w->comma = true; }
void jw_arr(jw_t *w)      { pre_value(w); putc_(w, '['); w->comma = false; }
void jw_arr_end(jw_t *w)  { putc_(w, ']'); w->comma = true; }

static void raw_str(jw_t *w, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    putc_(w, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            char e[2] = { '\\', (char)c };
            put(w, e, 2);
        } else if (c < 0x20) {
            char e[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 0xf] };
            put(w, e, 6);
        } else {
            putc_(w, (char)c);
        }
    }
    putc_(w, '"');
}

void jw_key(jw_t *w, const char *k)
{
    pre_value(w);
    raw_str(w, k);
    putc_(w, ':');
    w->after_key = true;
}

void jw_str(jw_t *w, const char *s)
{
    pre_value(w);
    raw_str(w, s);
    w->comma = true;
}

static void put_uint(jw_t *w, uint64_t v)
{
    char tmp[20];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n) {
        putc_(w, tmp[--n]);
    }
}

void jw_int(jw_t *w, int64_t v)
{
    pre_value(w);
    if (v < 0) {
        putc_(w, '-');
        put_uint(w, (uint64_t)(-(v + 1)) + 1);
    } else {
        put_uint(w, (uint64_t)v);
    }
    w->comma = true;
}

void jw_bool(jw_t *w, bool v)
{
    pre_value(w);
    if (v) put(w, "true", 4); else put(w, "false", 5);
    w->comma = true;
}

void jw_fixed(jw_t *w, int32_t v, int decimals)
{
    pre_value(w);
    uint32_t a;
    if (v < 0) {
        putc_(w, '-');
        a = (uint32_t)(-(int64_t)v);
    } else {
        a = (uint32_t)v;
    }
    uint32_t scale = 1;
    for (int i = 0; i < decimals; i++) {
        scale *= 10;
    }
    put_uint(w, a / scale);
    if (decimals > 0) {
        putc_(w, '.');
        uint32_t frac = a % scale;
        for (uint32_t s = scale / 10; s; s /= 10) {
            putc_(w, (char)('0' + (frac / s) % 10));
        }
    }
    w->comma = true;
}

void jw_hex(jw_t *w, const uint8_t *p, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    pre_value(w);
    putc_(w, '"');
    for (size_t i = 0; i < n; i++) {
        char e[2] = { hex[p[i] >> 4], hex[p[i] & 0xf] };
        put(w, e, 2);
    }
    putc_(w, '"');
    w->comma = true;
}

/* ------------------------------------------------------------------ */
/* Reader                                                              */

bool jr_parse(jr_t *r, const char *js, size_t len, jsmntok_t *toks, int max)
{
    jsmn_parser p;
    jsmn_init(&p);
    int n = jsmn_parse(&p, js, len, toks, (unsigned)max);
    r->js = js;
    r->t = toks;
    r->n = n > 0 ? n : 0;
    return n > 0;
}

int jr_skip(const jr_t *r, int i)
{
    int end = r->t[i].end;
    for (i++; i < r->n && r->t[i].start < end; i++) {
    }
    return i;
}

static bool tok_eq(const jr_t *r, int i, const char *s)
{
    const jsmntok_t *t = &r->t[i];
    size_t n = (size_t)(t->end - t->start);
    return t->type == JSMN_STRING && strlen(s) == n && memcmp(r->js + t->start, s, n) == 0;
}

int jr_find(const jr_t *r, int obj, const char *key)
{
    if (obj < 0 || obj >= r->n || r->t[obj].type != JSMN_OBJECT) {
        return -1;
    }
    int i = obj + 1;
    for (int k = 0; k < r->t[obj].size && i + 1 < r->n; k++) {
        if (tok_eq(r, i, key)) {
            return i + 1;
        }
        i = jr_skip(r, i + 1);
    }
    return -1;
}

bool jr_is_obj(const jr_t *r, int i) { return i >= 0 && i < r->n && r->t[i].type == JSMN_OBJECT; }
bool jr_is_arr(const jr_t *r, int i) { return i >= 0 && i < r->n && r->t[i].type == JSMN_ARRAY; }

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool jr_str(const jr_t *r, int i, char *dst, size_t cap)
{
    if (i < 0 || i >= r->n || r->t[i].type != JSMN_STRING || cap == 0) {
        return false;
    }
    const char *s = r->js + r->t[i].start;
    const char *e = r->js + r->t[i].end;
    size_t n = 0;
    while (s < e) {
        char c = *s++;
        if (c == '\\') {
            if (s >= e) return false;
            char x = *s++;
            switch (x) {
            case '"': case '\\': case '/': c = x; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                /* Only \u00XX (Latin-1 range as raw byte) is supported. */
                if (e - s < 4 || s[0] != '0' || s[1] != '0') return false;
                int hi = hexval(s[2]), lo = hexval(s[3]);
                if (hi < 0 || lo < 0) return false;
                c = (char)(hi << 4 | lo);
                s += 4;
                break;
            }
            default:
                return false;
            }
        }
        if (n + 1 >= cap) {
            return false;
        }
        dst[n++] = c;
    }
    dst[n] = '\0';
    return true;
}

bool jr_fixed(const jr_t *r, int i, int decimals, int32_t *out)
{
    if (i < 0 || i >= r->n || r->t[i].type != JSMN_PRIMITIVE) {
        return false;
    }
    const char *s = r->js + r->t[i].start;
    const char *e = r->js + r->t[i].end;
    bool neg = false;
    if (s < e && *s == '-') {
        neg = true;
        s++;
    }
    if (s >= e || *s < '0' || *s > '9') {
        return false;
    }
    int64_t v = 0;
    while (s < e && *s >= '0' && *s <= '9') {
        v = v * 10 + (*s++ - '0');
        if (v > INT32_MAX) return false;
    }
    int d = 0;
    if (s < e && *s == '.') {
        s++;
        if (s >= e || *s < '0' || *s > '9') return false;
        while (s < e && *s >= '0' && *s <= '9') {
            if (d < decimals) {
                v = v * 10 + (*s - '0');
                d++;
            }
            s++;
        }
    }
    if (s != e) {
        return false; /* exponent or junk */
    }
    for (; d < decimals; d++) {
        v *= 10;
    }
    if (v > INT32_MAX) {
        return false;
    }
    *out = neg ? -(int32_t)v : (int32_t)v;
    return true;
}

bool jr_int(const jr_t *r, int i, int32_t *out)
{
    if (i < 0 || i >= r->n || r->t[i].type != JSMN_PRIMITIVE) {
        return false;
    }
    for (int k = r->t[i].start; k < r->t[i].end; k++) {
        if (r->js[k] == '.') return false;
    }
    return jr_fixed(r, i, 0, out);
}

bool jr_u64(const jr_t *r, int i, uint64_t *out)
{
    if (i < 0 || i >= r->n || r->t[i].type != JSMN_PRIMITIVE) {
        return false;
    }
    uint64_t v = 0;
    int n = 0;
    for (int k = r->t[i].start; k < r->t[i].end; k++, n++) {
        char c = r->js[k];
        if (c < '0' || c > '9' || n >= 19) return false;
        v = v * 10 + (uint64_t)(c - '0');
    }
    if (n == 0) return false;
    *out = v;
    return true;
}

bool jr_bool(const jr_t *r, int i, bool *out)
{
    if (i < 0 || i >= r->n || r->t[i].type != JSMN_PRIMITIVE) {
        return false;
    }
    const char *s = r->js + r->t[i].start;
    int n = r->t[i].end - r->t[i].start;
    if (n == 4 && memcmp(s, "true", 4) == 0) { *out = true; return true; }
    if (n == 5 && memcmp(s, "false", 5) == 0) { *out = false; return true; }
    return false;
}
