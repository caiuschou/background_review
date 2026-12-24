/* Minimal JSON reader/escaper: just enough for hook payloads and transcripts. */
#ifndef BGR_JSON_H
#define BGR_JSON_H

#include <stddef.h>
#include "util.h"

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;

typedef struct jval {
    jtype type;
    double num;            /* J_NUM, J_BOOL (0/1) */
    char *str;             /* J_STR, UTF-8, NUL-terminated */
    char *key;             /* member name when the parent is an object */
    struct jval *child;    /* first element (J_ARR, J_OBJ) */
    struct jval *next;     /* next sibling */
} jval;

/* Returns NULL on malformed input. Free with json_free. */
jval *json_parse(const char *text, size_t len);
void json_free(jval *v);

/* All accept v == NULL, so lookups can be chained. */
const jval *json_get(const jval *v, const char *key);
const char *json_str(const jval *v, const char *key, const char *dflt);
double json_num(const jval *v, const char *key, double dflt);
int json_true(const jval *v, const char *key);

/* Appends v as JSON text. */
void json_dump(buf *out, const jval *v);

/* Appends s as a quoted JSON string. */
void json_quote(buf *out, const char *s);

#endif
