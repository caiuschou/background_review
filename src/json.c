#include "json.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 200

typedef struct {
    const char *p, *end;
    int depth;
} parser;

static void skip_ws(parser *ps) {
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
        ps->p++;
}

static int hex4(parser *ps, unsigned *out) {
    unsigned v = 0;
    int i;
    if (ps->end - ps->p < 4) return 0;
    for (i = 0; i < 4; i++) {
        char c = *ps->p++;
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static void put_utf8(buf *b, unsigned cp) {
    char t[4];
    if (cp == 0) return; /* strings are NUL-terminated: drop embedded NULs */
    if (cp < 0x80) {
        t[0] = (char)cp;
        buf_add(b, t, 1);
    } else if (cp < 0x800) {
        t[0] = (char)(0xC0 | (cp >> 6));
        t[1] = (char)(0x80 | (cp & 0x3F));
        buf_add(b, t, 2);
    } else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | (cp >> 12));
        t[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (char)(0x80 | (cp & 0x3F));
        buf_add(b, t, 3);
    } else {
        t[0] = (char)(0xF0 | (cp >> 18));
        t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        t[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[3] = (char)(0x80 | (cp & 0x3F));
        buf_add(b, t, 4);
    }
}

/* ps->p is on the opening quote. */
static char *parse_string(parser *ps) {
    buf b = {0};
    ps->p++;
    while (ps->p < ps->end) {
        const char *run = ps->p;
        while (ps->p < ps->end && *ps->p != '"' && *ps->p != '\\') ps->p++;
        buf_add(&b, run, (size_t)(ps->p - run));
        if (ps->p >= ps->end) break;
        if (*ps->p++ == '"') return buf_take(&b);
        if (ps->p >= ps->end) break;
        switch (*ps->p++) {
        case '"': buf_add(&b, "\"", 1); break;
        case '\\': buf_add(&b, "\\", 1); break;
        case '/': buf_add(&b, "/", 1); break;
        case 'b': buf_add(&b, "\b", 1); break;
        case 'f': buf_add(&b, "\f", 1); break;
        case 'n': buf_add(&b, "\n", 1); break;
        case 'r': buf_add(&b, "\r", 1); break;
        case 't': buf_add(&b, "\t", 1); break;
        case 'u': {
            unsigned hi, lo;
            if (!hex4(ps, &hi)) goto fail;
            if (hi >= 0xD800 && hi < 0xDC00) {
                const char *save = ps->p;
                if (ps->end - ps->p >= 6 && ps->p[0] == '\\' && ps->p[1] == 'u') {
                    ps->p += 2;
                    if (!hex4(ps, &lo)) goto fail;
                    if (lo >= 0xDC00 && lo < 0xE000) {
                        put_utf8(&b, 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00));
                        break;
                    }
                    ps->p = save;
                }
                hi = 0xFFFD; /* lone surrogate */
            } else if (hi >= 0xDC00 && hi < 0xE000) {
                hi = 0xFFFD;
            }
            put_utf8(&b, hi);
            break;
        }
        default: goto fail;
        }
    }
fail:
    buf_free(&b);
    return NULL;
}

static jval *parse_value(parser *ps);

static int parse_members(parser *ps, jval *v, char close) {
    jval **tail = &v->child;
    ps->p++;
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == close) {
        ps->p++;
        return 1;
    }
    for (;;) {
        char *key = NULL;
        jval *item;
        skip_ws(ps);
        if (close == '}') {
            if (ps->p >= ps->end || *ps->p != '"' || !(key = parse_string(ps))) return 0;
            skip_ws(ps);
            if (ps->p >= ps->end || *ps->p != ':') {
                free(key);
                return 0;
            }
            ps->p++;
        }
        item = parse_value(ps);
        if (!item) {
            free(key);
            return 0;
        }
        item->key = key;
        *tail = item;
        tail = &item->next;
        skip_ws(ps);
        if (ps->p >= ps->end) return 0;
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p != close) return 0;
        ps->p++;
        return 1;
    }
}

static int literal(parser *ps, const char *word) {
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, word, n) != 0) return 0;
    ps->p += n;
    return 1;
}

static jval *parse_value(parser *ps) {
    jval *v = xcalloc(1, sizeof *v);
    int ok = 0;
    skip_ws(ps);
    if (ps->p >= ps->end || ++ps->depth > MAX_DEPTH) {
        json_free(v);
        return NULL;
    }
    switch (*ps->p) {
    case '{': v->type = J_OBJ; ok = parse_members(ps, v, '}'); break;
    case '[': v->type = J_ARR; ok = parse_members(ps, v, ']'); break;
    case '"': v->type = J_STR; ok = (v->str = parse_string(ps)) != NULL; break;
    case 't': v->type = J_BOOL; v->num = 1; ok = literal(ps, "true"); break;
    case 'f': v->type = J_BOOL; ok = literal(ps, "false"); break;
    case 'n': ok = literal(ps, "null"); break;
    default: {
        char num[64], *stop;
        size_t n = 0;
        while (ps->p + n < ps->end && n < sizeof num - 1 && ps->p[n] && strchr("+-.0123456789eE", ps->p[n])) {
            num[n] = ps->p[n];
            n++;
        }
        num[n] = 0;
        v->type = J_NUM;
        v->num = strtod(num, &stop);
        ok = n > 0 && *stop == 0;
        ps->p += n;
    }
    }
    ps->depth--;
    if (!ok) {
        json_free(v);
        return NULL;
    }
    return v;
}

jval *json_parse(const char *text, size_t len) {
    parser ps;
    jval *v;
    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
        text += 3;
        len -= 3;
    }
    ps.p = text;
    ps.end = text + len;
    ps.depth = 0;
    v = parse_value(&ps);
    skip_ws(&ps);
    if (v && ps.p != ps.end) {
        json_free(v);
        return NULL;
    }
    return v;
}

void json_free(jval *v) {
    while (v) {
        jval *next = v->next;
        json_free(v->child);
        free(v->str);
        free(v->key);
        free(v);
        v = next;
    }
}

const jval *json_get(const jval *v, const char *key) {
    const jval *c;
    if (!v || v->type != J_OBJ) return NULL;
    for (c = v->child; c; c = c->next)
        if (strcmp(c->key, key) == 0) return c;
    return NULL;
}

const char *json_str(const jval *v, const char *key, const char *dflt) {
    const jval *c = json_get(v, key);
    return c && c->type == J_STR ? c->str : dflt;
}

double json_num(const jval *v, const char *key, double dflt) {
    const jval *c = json_get(v, key);
    return c && c->type == J_NUM ? c->num : dflt;
}

int json_true(const jval *v, const char *key) {
    const jval *c = json_get(v, key);
    return c && c->type == J_BOOL && c->num != 0;
}

void json_quote(buf *out, const char *s) {
    buf_puts(out, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') buf_puts(out, "\\\"");
        else if (c == '\\') buf_puts(out, "\\\\");
        else if (c == '\n') buf_puts(out, "\\n");
        else if (c < 0x20) buf_printf(out, "\\u%04x", c);
        else buf_add(out, s, 1);
    }
    buf_puts(out, "\"");
}

void json_dump(buf *out, const jval *v) {
    const jval *c;
    if (!v || v->type == J_NULL) buf_puts(out, "null");
    else if (v->type == J_BOOL) buf_puts(out, v->num != 0 ? "true" : "false");
    else if (v->type == J_NUM) buf_printf(out, "%.17g", v->num);
    else if (v->type == J_STR) json_quote(out, v->str);
    else {
        buf_puts(out, v->type == J_ARR ? "[" : "{");
        for (c = v->child; c; c = c->next) {
            if (c != v->child) buf_puts(out, ", ");
            if (v->type == J_OBJ) {
                json_quote(out, c->key);
                buf_puts(out, ": ");
            }
            json_dump(out, c);
        }
        buf_puts(out, v->type == J_ARR ? "]" : "}");
    }
}
