#include "changes.h"
#include "library.h"
#include "merge.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_CONTENT (64 * 1024)

static int is_skill(const jval *c) { return strcmp(json_str(c, "kind", ""), "skill") == 0; }

char *change_label(const jval *c) {
    if (is_merge(c)) return merge_label(c);
    return strf("%s %s (%s)", json_str(c, "kind", "?"), json_str(c, "path", "?"), json_str(c, "op", "?"));
}

static int ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* Relative path made of plain names: letters, digits, '-', '_', '.', and UTF-8; no leading dot.
 * That excludes "..", drive letters, alternate data streams and backslashes. */
static int plain_path(const char *p, int *parts) {
    int start = 1;
    size_t n = strlen(p);
    *parts = 1;
    if (n == 0 || n > 200) return 0;
    for (; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '/') {
            if (start || p[-1] == '.') return 0;
            start = 1;
            (*parts)++;
            continue;
        }
        if (start && c == '.') return 0;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.' || c >= 0x80)) return 0;
        start = 0;
    }
    return !start && p[-1] != '.';
}

const char *skill_path_problem(const char *p, int assets) {
    const char *rest;
    int parts;
    if (!plain_path(p, &parts)) return "path is not a plain relative path";
    if (strncmp(p, "synced/", 7) == 0) return "skills/synced is managed by claude.ai";
    rest = strchr(p, '/');
    if (!rest) return "skill paths are <skill>/SKILL.md or <skill>/references|templates|scripts/<file>";
    rest++;
    if (strcmp(rest, "SKILL.md") == 0) return NULL;
    if (parts == 3 && (strncmp(rest, "references/", 11) == 0 || strncmp(rest, "templates/", 10) == 0 ||
                       strncmp(rest, "scripts/", 8) == 0 || (assets && strncmp(rest, "assets/", 7) == 0)))
        return NULL;
    return "skill paths are <skill>/SKILL.md or <skill>/references|templates|scripts/<file>";
}

static const char *path_problem(const jval *c) {
    const char *p = json_str(c, "path", "");
    int parts;
    if (is_skill(c)) return skill_path_problem(p, 0);
    if (!plain_path(p, &parts)) return "path is not a plain relative path";
    if (parts != 1 || !ends_with(p, ".md")) return "memory files are <name>.md directly in the memory directory";
    return NULL;
}

/* Constructs Claude Code acts on by itself when a skill loads: `!` command injection,
 * and frontmatter that registers hooks or pre-approves tools. */
int auto_exec_count(const char *text) {
    static const char *const keys[] = {"hooks", "allowed-tools"};
    const char *p, *line;
    int n = 0;
    size_t i;
    for (p = text; (p = strstr(p, "!`")); p += 2) n++;
    for (p = text; (p = strstr(p, "```!")); p += 4) n++;
    for (line = text; line; line = strchr(line, '\n')) {
        if (*line == '\n') line++;
        p = line + strspn(line, " \t\"'");
        for (i = 0; i < 2; i++) {
            size_t k = strlen(keys[i]);
            if (strncmp(p, keys[i], k) == 0 && p[k + strspn(p + k, " \t\"'")] == ':') n++;
        }
    }
    return n;
}

static int skill_frontmatter_ok(const char *t) {
    const char *end;
    size_t eol = strcspn(t, "\r\n");
    if (eol != 3 || strncmp(t, "---", 3) != 0) return 0;
    end = strstr(t + 3, "\n---");
    if (!end) return 0;
    t = strstr(t, "\ndescription:");
    return t && t < end;
}

static size_t count_of(const char *hay, const char *needle, const char **first) {
    size_t n = 0;
    const char *p = hay;
    *first = NULL;
    while ((p = strstr(p, needle))) {
        if (!n++) *first = p;
        p += strlen(needle);
    }
    return n;
}

/* The deepest existing ancestor must resolve to inside root: no writing through links. */
int inside_root(const char *root, const char *path) {
    char *croot = plat_canonical(root), *p = xstrdup(path), *s, *c = NULL;
    int ok = 0;
    while (croot && !(c = plat_canonical(p)) && (s = strrchr(p, '/'))) {
        if (plat_exists(p)) break; /* dangling link */
        *s = 0;
    }
    if (croot && c) {
        size_t n = strlen(croot);
        ok = plat_path_eq_n(croot, c, n) && (c[n] == '/' || c[n] == 0);
    }
    free(croot);
    free(c);
    free(p);
    return ok;
}

static void to_crlf(char **s) {
    buf b = {0};
    const char *p;
    for (p = *s; *p; p++) {
        if (*p == '\n' && (p == *s || p[-1] != '\r')) buf_puts(&b, "\r");
        buf_add(&b, p, 1);
    }
    free(*s);
    *s = buf_take(&b);
}

char *change_render(const jval *c, const char *cur, size_t len, int may_rewrite, char **out_text) {
    const char *op = json_str(c, "op", ""), *rel = json_str(c, "path", ""), *hit;
    char *fresh = NULL, *why = NULL, *a = NULL, *b = NULL;
    buf out = {0};
    *out_text = NULL;
    if (cur && strlen(cur) != len) {
        why = xstrdup("existing file is binary");
    } else if (strcmp(op, "create") == 0 || (may_rewrite && strcmp(op, "write") == 0)) {
        const char *text = json_str(c, "content", "");
        if (cur && *op == 'c') why = xstrdup("file already exists");
        else if (!cur && *op == 'w') why = xstrdup("file does not exist");
        else if (!*text) why = xstrdup("empty content");
        else fresh = xstrdup(text);
    } else if (strcmp(op, "append") == 0) {
        const char *text = json_str(c, "content", "");
        if (!*text) why = xstrdup("empty content");
        else if (!cur && strcmp(rel, "MEMORY.md") != 0) why = xstrdup("file does not exist");
        else {
            a = xstrdup(text);
            if (cur && strstr(cur, "\r\n")) to_crlf(&a);
            if (cur && strstr(cur, a)) why = xstrdup("already present");
            else {
                if (cur) buf_puts(&out, cur);
                if (out.n && out.p[out.n - 1] != '\n') buf_puts(&out, "\n");
                buf_puts(&out, a);
                if (out.p[out.n - 1] != '\n') buf_puts(&out, "\n");
                fresh = buf_take(&out);
            }
        }
    } else if (strcmp(op, "replace") == 0) {
        a = xstrdup(json_str(c, "old", ""));
        b = xstrdup(json_str(c, "new", ""));
        if (!cur) why = xstrdup("file does not exist");
        else if (!*a) why = xstrdup("empty 'old'");
        else {
            size_t n;
            if (strstr(cur, "\r\n")) {
                to_crlf(&a);
                to_crlf(&b);
            }
            n = count_of(cur, a, &hit);
            if (n != 1) why = strf("'old' occurs %u times, expected exactly 1", (unsigned)n);
            else {
                buf_add(&out, cur, (size_t)(hit - cur));
                buf_puts(&out, b);
                buf_puts(&out, hit + strlen(a));
                fresh = buf_take(&out);
            }
        }
    } else {
        why = strf("unknown op '%s'", op);
    }
    if (fresh && strlen(fresh) > MAX_CONTENT) why = xstrdup("file would exceed 64 KB");
    if (fresh && !why && is_skill(c)) {
        if (auto_exec_count(fresh) > (cur ? auto_exec_count(cur) : 0))
            why = xstrdup("adds a construct that runs by itself (!`cmd`, hooks:, allowed-tools:)");
        else if (ends_with(rel, "/SKILL.md") && !skill_frontmatter_ok(fresh))
            why = xstrdup("SKILL.md needs frontmatter with a description");
    }
    free(a);
    free(b);
    if (why) free(fresh);
    else *out_text = fresh;
    return why;
}

/* Memory keeps a copy of the previous version; skills go through the library, which can undo them. */
static char *memory_write(const roots *r, const char *rel, const char *path, const char *cur, size_t len, const char *fresh) {
    char *why = NULL;
    plat_mkdirs(r->memory_dir);
    if (cur) {
        char *dir = strf("%s/backups", r->data_dir), *bak = strf("%s/%lld-%u-memory-%s", dir, (long long)time(NULL), plat_pid(), rel);
        plat_mkdirs(dir);
        if (!plat_exists(bak) && !write_file(bak, cur, len)) why = xstrdup("cannot write backup");
        free(bak);
        free(dir);
    }
    if (!why && !write_file(path, fresh, strlen(fresh))) why = strf("cannot write %s", path);
    return why;
}

char *change_apply(const roots *r, const jval *c, int check_only, char **id) {
    const char *kind = json_str(c, "kind", ""), *rel = json_str(c, "path", ""), *root, *bad;
    char *path, *cur, *fresh = NULL, *why = NULL;
    size_t len = 0;

    if (strcmp(kind, "skill") != 0 && strcmp(kind, "memory") != 0) return strf("unknown kind '%s'", kind);
    if ((bad = path_problem(c))) return xstrdup(bad);
    root = is_skill(c) ? r->skills_dir : r->memory_dir;
    path = strf("%s/%s", root, rel);
    if (plat_is_dir(root) && !inside_root(root, path)) {
        free(path);
        return xstrdup("path leaves its directory through a link");
    }
    cur = read_file(path, &len);
    if (!cur && plat_exists(path)) why = xstrdup("the path is not a readable file");
    else why = change_render(c, cur, len, 0, &fresh);
    if (!why && !check_only) {
        if (is_skill(c)) {
            edit e = {0};
            char *label = change_label(c);
            e.path = (char *)rel;
            e.data = fresh;
            e.n = strlen(fresh);
            e.expect = cur ? hash_hex(cur, len) : xstrdup("");
            why = library_commit(r, "write", label, &e, 1, id);
            free(e.expect);
            free(label);
        } else {
            why = memory_write(r, rel, path, cur, len, fresh);
        }
    }
    free(path);
    free(cur);
    free(fresh);
    return why;
}

static const char *const fields[] = {"kind", "path", "op", "content", "old", "new", "reason"};

char *pending_store(const roots *r, const char *text) {
    static int seq;
    char *dir = strf("%s/pending", r->data_dir), *id, *path;
    int ok;
    plat_mkdirs(dir);
    do {
        id = strf("%llx%02x", (unsigned long long)time(NULL) & 0xFFFFFFF, seq++ & 0xFF);
        path = strf("%s/%s.json", dir, id);
        if (!plat_exists(path)) break;
        free(id);
        free(path);
    } while (1);
    ok = write_file(path, text, strlen(text));
    free(path);
    free(dir);
    if (!ok) {
        free(id);
        return NULL;
    }
    return id;
}

char *pending_add(const roots *r, const jval *c) {
    char *id;
    buf b = {0};
    size_t i;
    for (i = 0; i < sizeof fields / sizeof *fields; i++) {
        const char *v = json_str(c, fields[i], NULL);
        if (!v) continue;
        buf_printf(&b, "%s\n  \"%s\": ", b.n ? "," : "{", fields[i]);
        json_quote(&b, v);
    }
    /* Memory belongs to a project; approval may come from a session in another one. */
    buf_puts(&b, ",\n  \"root\": ");
    json_quote(&b, is_skill(c) ? r->skills_dir : r->memory_dir);
    buf_puts(&b, "\n}\n");
    id = pending_store(r, b.p);
    buf_free(&b);
    return id;
}

/* Calls fn for every queued change; names are "<id>.json". */
typedef void pending_fn(void *ctx, const char *id, const char *path, const jval *c);

static size_t each_pending(const roots *r, pending_fn *fn, void *ctx) {
    char *dir = strf("%s/pending", r->data_dir);
    size_t i, n, seen = 0;
    char **names = plat_list(dir, &n);
    for (i = 0; i < n; i++) {
        if (ends_with(names[i], ".json")) {
            char *path = strf("%s/%s", dir, names[i]);
            size_t len;
            char *text = read_file(path, &len);
            jval *c = text ? json_parse(text, len) : NULL;
            names[i][strlen(names[i]) - 5] = 0;
            seen++;
            if (fn) fn(ctx, names[i], path, c);
            json_free(c);
            free(text);
            free(path);
        }
        free(names[i]);
    }
    free(names);
    free(dir);
    return seen;
}

size_t pending_count(const roots *r) { return each_pending(r, NULL, NULL); }

static void count_merge(void *ctx, const char *id, const char *path, const jval *c) {
    (void)id;
    (void)path;
    if (is_merge(c)) ++*(size_t *)ctx;
}

size_t pending_merges(const roots *r) {
    size_t n = 0;
    each_pending(r, count_merge, &n);
    return n;
}

typedef struct {
    buf out;
    int full;
} list_ctx;

static void list_one(void *vctx, const char *id, const char *path, const jval *c) {
    list_ctx *x = vctx;
    char *label = change_label(c);
    (void)path;
    buf_printf(&x->out, "[%s] %s\n    in %s\n    %s\n", id, label, json_str(c, "root", "?"), json_str(c, "reason", ""));
    if (is_merge(c)) merge_describe(&x->out, c, x->full);
    else if (x->full) {
        if (json_str(c, "old", NULL)) buf_printf(&x->out, "--- old\n%s\n+++ new\n%s\n", json_str(c, "old", ""), json_str(c, "new", ""));
        else buf_printf(&x->out, "+++\n%s\n", json_str(c, "content", ""));
    }
    free(label);
}

char *pending_list(const roots *r, int full) {
    list_ctx x = {{0}, 0};
    x.full = full;
    if (!each_pending(r, list_one, &x)) buf_puts(&x.out, "Nothing pending.\n");
    return buf_take(&x.out);
}

typedef struct {
    const roots *r;
    const char *ids;
    int approve, hits;
    buf out;
} decide_ctx;

static int id_listed(const char *ids, const char *id) {
    size_t n = strlen(id);
    while (*(ids += strspn(ids, " \t\r\n"))) {
        size_t w = strcspn(ids, " \t\r\n");
        if ((w == 3 && strncmp(ids, "all", 3) == 0) || (w == n && strncmp(ids, id, n) == 0)) return 1;
        ids += w;
    }
    return 0;
}

static void decide_one(void *vctx, const char *id, const char *path, const jval *c) {
    decide_ctx *x = vctx;
    roots r = *x->r;
    char *label, *why, *undo = NULL;
    if (!id_listed(x->ids, id)) return;
    x->hits++;
    r.memory_dir = r.skills_dir = (char *)json_str(c, "root", "");
    label = change_label(c);
    if (!x->approve) why = NULL;
    else if (!c || !*r.memory_dir) why = xstrdup("unreadable proposal");
    else why = is_merge(c) ? merge_apply(&r, c, 0, &undo) : change_apply(&r, c, 0, &undo);
    if (why) {
        buf_printf(&x->out, "[%s] %s: NOT applied, %s (still pending)\n", id, label, why);
    } else {
        buf_printf(&x->out, "[%s] %s: %s\n", id, label, x->approve ? "applied" : "rejected");
        if (undo) buf_printf(&x->out, "    undo: /bgreview:rollback %s\n", undo);
        if (x->approve && is_merge(c)) buf_puts(&x->out, json_str(c, "mentions", ""));
        remove(path);
    }
    free(undo);
    free(why);
    free(label);
}

char *pending_decide(const roots *r, const char *ids, int approve) {
    decide_ctx x = {0};
    x.r = r;
    x.ids = ids;
    x.approve = approve;
    each_pending(r, decide_one, &x);
    if (!x.hits) buf_puts(&x.out, "No pending change matches. Give an id from the pending list, or 'all'.\n");
    return buf_take(&x.out);
}
