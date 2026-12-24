#define _CRT_SECURE_NO_WARNINGS
#define _FILE_OFFSET_BITS 64
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define fseek64 _fseeki64
#define ftell64 _ftelli64
#else
#define fseek64 fseeko
#define ftell64 ftello
#endif

static void oom(void) {
    fputs("bgreview: out of memory\n", stderr);
    exit(1);
}

void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n, size);
    if (!p) oom();
    return p;
}

void *xrealloc(void *p, size_t size) {
    p = realloc(p, size);
    if (!p) oom();
    return p;
}

char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xcalloc(n, 1), s, n);
}

void buf_add(buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = xrealloc(b->p, b->cap);
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

void buf_puts(buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_vprintf(buf *b, const char *fmt, va_list ap) {
    va_list again;
    int n;
    char *t;
    va_copy(again, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    if (n >= 0) {
        t = xcalloc((size_t)n + 1, 1);
        vsnprintf(t, (size_t)n + 1, fmt, again);
        buf_add(b, t, (size_t)n);
        free(t);
    }
    va_end(again);
}

void buf_printf(buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(b, fmt, ap);
    va_end(ap);
}

char *strf(const char *fmt, ...) {
    buf b = {0};
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&b, fmt, ap);
    va_end(ap);
    return buf_take(&b);
}

char *buf_take(buf *b) {
    char *p = b->p ? b->p : xcalloc(1, 1);
    memset(b, 0, sizeof *b);
    return p;
}

void buf_free(buf *b) {
    free(b->p);
    memset(b, 0, sizeof *b);
}

size_t utf8_cut(const char *s, size_t max) {
    size_t n = strlen(s);
    if (n <= max) return n;
    while (max > 0 && ((unsigned char)s[max] & 0xC0) == 0x80) max--;
    return max;
}

char *read_from(const char *path, long long off, size_t *len) {
    FILE *f = fopen(path, "rb");
    long long size;
    char *p;
    size_t got;
    if (!f) return NULL;
    if (fseek64(f, 0, SEEK_END) != 0 || (size = ftell64(f)) < 0) {
        fclose(f);
        return NULL;
    }
    if (off > size) off = size;
    fseek64(f, off, SEEK_SET);
    p = xcalloc((size_t)(size - off) + 1, 1);
    got = fread(p, 1, (size_t)(size - off), f);
    fclose(f);
    p[got] = 0;
    if (len) *len = got;
    return p;
}

char *read_file(const char *path, size_t *len) { return read_from(path, 0, len); }

int write_file(const char *path, const char *data, size_t n) {
    char *tmp = strf("%s.tmp%u", path, plat_pid());
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    if (f) {
        ok = fwrite(data, 1, n, f) == n;
        if (fclose(f) != 0) ok = 0;
        if (ok) ok = plat_replace(tmp, path);
        if (!ok) remove(tmp);
    }
    free(tmp);
    return ok;
}

int append_file(const char *path, const char *data) {
    FILE *f = fopen(path, "ab");
    int ok;
    if (!f) return 0;
    ok = fputs(data, f) >= 0;
    return fclose(f) == 0 && ok;
}

char *hash_hex(const char *data, size_t n) {
    unsigned long long h = 14695981039346656037ULL;
    while (n--) h = (h ^ (unsigned char)*data++) * 1099511628211ULL;
    return strf("%016llx", h);
}
