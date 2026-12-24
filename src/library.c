#define _CRT_SECURE_NO_WARNINGS
#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_TREE_FILES 500
#define MAX_TREE_BYTES (16 * 1024 * 1024)

void edits_free(edit *e, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        free(e[i].path);
        free(e[i].data);
        free(e[i].expect);
        free(e[i].like);
    }
    free(e);
}

/* ---- ledger ---- */

typedef void entry_fn(void *ctx, const jval *entry);

static void each_entry(const roots *r, entry_fn *fn, void *ctx) {
    char *path = strf("%s/ledger.jsonl", r->data_dir), *text = read_file(path, NULL), *p = text;
    while (p && *p) {
        size_t n = strcspn(p, "\n");
        jval *v = json_parse(p, n);
        if (v) fn(ctx, v);
        json_free(v);
        p += n;
        if (*p) p++;
    }
    free(text);
    free(path);
}

typedef struct {
    const char *id;
    char *text;
} find_ctx;

static void find_entry(void *vctx, const jval *v) {
    find_ctx *x = vctx;
    if (json_get(v, "files") && strcmp(json_str(v, "id", ""), x->id) == 0) {
        buf b = {0};
        free(x->text);
        json_dump(&b, v);
        x->text = buf_take(&b);
    }
}

/* The change with this id, or NULL. */
static jval *entry_by_id(const roots *r, const char *id) {
    find_ctx x = {0};
    jval *v;
    x.id = id;
    each_entry(r, find_entry, &x);
    v = x.text ? json_parse(x.text, strlen(x.text)) : NULL;
    free(x.text);
    return v;
}

static void *library_lock(const roots *r) {
    char *dir = strf("%s/locks", r->data_dir), *path = strf("%s/library.lock", dir);
    void *lock;
    plat_mkdirs(dir);
    lock = plat_lock_wait(path, 1, 3000);
    free(path);
    free(dir);
    return lock;
}

static void entry_head(buf *b, const char *id, const char *op, const char *root) {
    char stamp[32];
    time_t now = time(NULL);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", localtime(&now));
    buf_printf(b, "{\"id\": \"%s\", \"time\": \"%s\", \"op\": \"%s\", \"root\": ", id, stamp, op);
    json_quote(b, root);
}

static int ledger_append(const roots *r, const char *line) {
    char *path = strf("%s/ledger.jsonl", r->data_dir), *full = strf("%s\n", line);
    int ok = append_file(path, full);
    free(full);
    free(path);
    return ok;
}

/* ---- writing ---- */

/* Hash of a file, "" when nothing is there, NULL when it is something that cannot be read as a file. */
static char *hash_of(const char *path, char **data, size_t *n) {
    char *text, *h;
    size_t len;
    if (data) *data = NULL;
    if (!plat_exists(path)) return xstrdup("");
    if (plat_is_dir(path) || !(text = read_file(path, &len))) return NULL;
    h = hash_hex(text, len);
    if (data) {
        *data = text;
        *n = len;
    } else {
        free(text);
    }
    return h;
}

static int write_with_dirs(const char *path, const char *data, size_t n) {
    char *dir = xstrdup(path);
    int ok;
    *strrchr(dir, '/') = 0;
    ok = plat_mkdirs(dir) && write_file(path, data, n);
    free(dir);
    return ok;
}

/* Removes a file and the directories it leaves empty, up to but not including root. */
static int remove_with_dirs(const char *root, const char *path) {
    char *p, *s;
    if (!plat_remove(path)) return 0;
    p = xstrdup(path);
    while ((s = strrchr(p, '/')) && (size_t)(s - p) > strlen(root)) {
        *s = 0;
        if (!plat_rmdir(p)) break;
    }
    free(p);
    return 1;
}

/* Puts back what an unfinished change replaced. Files that are in neither state were edited by someone
 * else since, and are left alone. Returns 0 when something could not be put back. */
static int restore(const roots *r, const jval *entry) {
    const char *root = json_str(entry, "root", ""), *id = json_str(entry, "id", "");
    const jval *files = json_get(entry, "files"), *f;
    int ok = 1;
    for (f = files ? files->child : NULL; f; f = f->next) {
        const char *rel = json_str(f, "path", ""), *before = json_str(f, "before", ""), *after = json_str(f, "after", "");
        char *live = strf("%s/%s", root, rel), *kept = strf("%s/archive/%s/%s", r->data_dir, id, rel);
        char *now = hash_of(live, NULL, NULL);
        if (!now) {
            ok = 0;
        } else if (strcmp(now, before) != 0 && strcmp(now, after) == 0) {
            if (!inside_root(root, live)) {
                ok = 0;
            } else if (!*before) {
                if (!remove_with_dirs(root, live)) ok = 0;
            } else {
                size_t n;
                char *data = read_file(kept, &n);
                if (!data || !write_with_dirs(live, data, n)) ok = 0;
                else plat_copy_mode(kept, live);
                free(data);
            }
        }
        free(now);
        free(kept);
        free(live);
    }
    return ok;
}

/* Written in place, never deleted: see plat_lock_wait. A torn journal is harmless, because the skills are
 * only touched once it is complete. */
static int journal_write(const char *path, const char *text) {
    FILE *f;
    int i, ok;
    for (i = 0; !(f = fopen(path, "wb")); i++) {
        if (i == 40) return 0;
        plat_sleep_ms(50);
    }
    ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok;
}

/* With the lock held. Returns 0 when an earlier change is still half written. */
static int recover_locked(const roots *r) {
    char *path = strf("%s/journal.json", r->data_dir), *text;
    size_t n;
    int ok = 1;
    text = read_file(path, &n);
    if (!text) {
        ok = !plat_exists(path);
    } else if (*text) {
        jval *v = json_parse(text, n), *done = v ? entry_by_id(r, json_str(v, "id", "")) : NULL;
        if (v && !done) ok = restore(r, v);
        if (ok) ok = journal_write(path, "");
        json_free(done);
        json_free(v);
    }
    free(text);
    free(path);
    return ok;
}

void library_recover(const roots *r) {
    char *path = strf("%s/journal.json", r->data_dir), *lock_path = strf("%s/locks/library.lock", r->data_dir);
    char *text = read_file(path, NULL);
    void *lock;
    /* A taken lock means the change is being written right now, not that it was cut off. */
    if (text && *text && (lock = plat_lock_wait(lock_path, 1, 0))) {
        recover_locked(r);
        plat_unlock(lock);
    }
    free(text);
    free(lock_path);
    free(path);
}

static char *write_edits(const char *root, const char *kept, const edit *e, size_t n) {
    size_t i;
    int pass;
    for (pass = 0; pass < 2; pass++) /* writes first: a removed file may still lend its permissions */
        for (i = 0; i < n; i++) {
            char *live = strf("%s/%s", root, e[i].path), *old = strf("%s/%s", kept, e[i].path), *why = NULL;
            if (pass == 0 && e[i].data) {
                if (!write_with_dirs(live, e[i].data, e[i].n)) why = strf("cannot write %s", live);
                else plat_copy_mode(e[i].like ? e[i].like : old, live);
            } else if (pass == 1 && !e[i].data && plat_exists(live) && !remove_with_dirs(root, live)) {
                why = strf("cannot remove %s", live);
            }
            free(old);
            free(live);
            if (why) return why;
        }
    return NULL;
}

char *library_commit(const roots *r, const char *op, const char *note, const edit *e, size_t n, char **id_out) {
    static int seq;
    const char *root = r->skills_dir;
    char *journal = strf("%s/journal.json", r->data_dir), *id = NULL, *kept = NULL, *why = NULL;
    void *lock = library_lock(r);
    buf line = {0};
    size_t i;
    int unfinished = 0;
    if (!lock) why = xstrdup("another change is being written");
    else if (!recover_locked(r)) why = strf("an interrupted change could not be undone yet, see %s", journal);
    else if (!plat_mkdirs(root)) why = strf("cannot create %s", root);
    while (!why && !kept) {
        id = strf("%llx%02x", (unsigned long long)time(NULL) & 0xFFFFFFF, seq++ & 0xFF);
        kept = strf("%s/archive/%s", r->data_dir, id);
        if (plat_exists(kept)) {
            free(kept);
            free(id);
            kept = id = NULL;
        }
    }
    if (!why) {
        if (!plat_mkdirs(kept)) why = strf("cannot create %s", kept);
        entry_head(&line, id, op, root);
        buf_puts(&line, ", \"note\": ");
        json_quote(&line, note);
        buf_puts(&line, ", \"files\": [");
    }
    for (i = 0; i < n && !why; i++) {
        char *live = strf("%s/%s", root, e[i].path), *old = strf("%s/%s", kept, e[i].path), *data = NULL, *now, *after;
        size_t len = 0;
        if (!inside_root(root, live)) {
            why = strf("%s leaves the skills directory through a link", e[i].path);
        } else if (!(now = hash_of(live, &data, &len))) {
            why = strf("cannot read %s", live);
        } else {
            if (e[i].expect && strcmp(e[i].expect, now) != 0) why = strf("%s changed in the meantime", e[i].path);
            else if (data && !write_with_dirs(old, data, len)) why = strf("cannot write %s", old);
            if (data && !why) plat_copy_mode(live, old);
            after = e[i].data ? hash_hex(e[i].data, e[i].n) : xstrdup("");
            buf_puts(&line, i ? ", {\"path\": " : "{\"path\": ");
            json_quote(&line, e[i].path);
            buf_printf(&line, ", \"before\": \"%s\", \"after\": \"%s\"}", now, after);
            free(after);
            free(now);
        }
        free(data);
        free(old);
        free(live);
    }
    if (!why) {
        buf_puts(&line, "]}");
        if (!journal_write(journal, line.p)) {
            why = strf("cannot write %s", journal);
        } else {
            why = write_edits(root, kept, e, n);
            if (!why && !ledger_append(r, line.p)) why = xstrdup("cannot write the ledger");
            if (!why || recover_locked(r)) {
                journal_write(journal, ""); /* when this fails, the ledger already shows the change as done */
            } else {
                unfinished = 1;
                char *more = strf("%s; the old files could not all be put back yet, they are in %s", why, kept);
                free(why);
                why = more;
            }
        }
    }
    if (why && kept && !unfinished) plat_remove_tree(kept);
    if (!why && id_out) *id_out = xstrdup(id);
    if (lock) plat_unlock(lock);
    buf_free(&line);
    free(kept);
    free(id);
    free(journal);
    return why;
}

/* ---- reading skills ---- */

static char *tree_walk(const char *dir, const char *rel, skill_tree *t, size_t *total) {
    size_t i, n;
    char **names = plat_list(dir, &n), *why = NULL;
    for (i = 0; i < n; i++) {
        char *path = strf("%s/%s", dir, names[i]), *r = *rel ? strf("%s/%s", rel, names[i]) : xstrdup(names[i]);
        if (why) {
        } else if (plat_is_link(path)) {
            why = strf("%s is a link", r);
        } else if (plat_is_dir(path)) {
            why = tree_walk(path, r, t, total);
        } else {
            skill_file f = {0};
            f.data = read_file(path, &f.n);
            *total += f.n;
            if (!f.data) {
                why = strf("cannot read %s", r);
            } else if (t->n >= MAX_TREE_FILES || *total > MAX_TREE_BYTES) {
                why = xstrdup("it is too large");
                free(f.data);
            } else {
                f.rel = xstrdup(r);
                t->v = xrealloc(t->v, (t->n + 1) * sizeof *t->v);
                t->v[t->n++] = f;
            }
        }
        free(r);
        free(path);
        free(names[i]);
    }
    free(names);
    return why;
}

char *tree_load(const roots *r, const char *skill, skill_tree *t) {
    char *dir = strf("%s/%s", r->skills_dir, skill), *why = NULL;
    size_t i, total = 0;
    buf b = {0};
    memset(t, 0, sizeof *t);
    if (!plat_is_dir(dir)) why = xstrdup("there is no such skill");
    else if (plat_is_link(dir)) why = xstrdup("it is a link");
    else why = tree_walk(dir, "", t, &total);
    if (!why && !tree_find(t, "SKILL.md")) why = xstrdup("it has no SKILL.md");
    for (i = 0; i < t->n; i++) {
        char *h = hash_hex(t->v[i].data, t->v[i].n);
        buf_printf(&b, "%s %s\n", h, t->v[i].rel);
        free(h);
    }
    t->hash = hash_hex(b.p ? b.p : "", b.n);
    buf_free(&b);
    free(dir);
    return why;
}

const skill_file *tree_find(const skill_tree *t, const char *rel) {
    size_t i;
    for (i = 0; i < t->n; i++)
        if (strcmp(t->v[i].rel, rel) == 0) return &t->v[i];
    return NULL;
}

void tree_free(skill_tree *t) {
    size_t i;
    for (i = 0; i < t->n; i++) {
        free(t->v[i].rel);
        free(t->v[i].data);
    }
    free(t->v);
    free(t->hash);
    memset(t, 0, sizeof *t);
}

/* ---- who owns what ---- */

typedef struct {
    const char *root, *skill, *main_file;
    int state;
} state_ctx;

static void replay(void *vctx, const jval *v) {
    state_ctx *x = vctx;
    const char *op = json_str(v, "op", "");
    const jval *files = json_get(v, "files"), *f;
    if (strcmp(json_str(v, "root", ""), x->root) != 0) return;
    if (strcmp(json_str(v, "skill", ""), x->skill) == 0) {
        if (strcmp(op, "adopt") == 0) x->state |= SKILL_MANAGED;
        else if (strcmp(op, "pin") == 0) x->state |= SKILL_PINNED;
        else if (strcmp(op, "unpin") == 0) x->state &= ~SKILL_PINNED;
    }
    /* Whoever writes the first SKILL.md owns the skill. */
    for (f = files ? files->child : NULL; f; f = f->next)
        if (strcmp(json_str(f, "path", ""), x->main_file) == 0) {
            if (!*json_str(f, "after", "")) x->state &= ~SKILL_MANAGED;
            else if (!*json_str(f, "before", "")) x->state |= SKILL_MANAGED;
        }
}

int library_state(const roots *r, const char *skill) {
    state_ctx x = {0};
    char *file = strf("%s/SKILL.md", skill);
    x.root = r->skills_dir;
    x.skill = skill;
    x.main_file = file;
    each_entry(r, replay, &x);
    free(file);
    return x.state;
}

/* A skill directory the user can name in a command. */
static char *name_problem(const roots *r, const char *skill) {
    char *path = strf("%s/SKILL.md", skill), *full = strf("%s/%s", r->skills_dir, path), *why = NULL;
    const char *bad = skill_path_problem(path, 0);
    if (!*skill) why = xstrdup("give a skill name");
    else if (bad || strchr(skill, '/')) why = xstrdup("that is not a plain skill name");
    else if (!plat_exists(full)) why = strf("there is no skill '%s' in %s", skill, r->skills_dir);
    free(full);
    free(path);
    return why;
}

/* Settings that act on a whole skill, so they would spread to, or vanish from, whatever it is merged with. */
static int has_own_settings(const char *text) {
    const char *end = strstr(text, "\n---"), *p = strstr(text, "\ndisable-model-invocation:");
    return auto_exec_count(text) > 0 || (p && end && p < end);
}

char *library_unmergeable(const roots *r, const char *skill) {
    int state = library_state(r, skill);
    char *why = name_problem(r, skill);
    skill_tree t;
    if (why) return why;
    if (!(state & SKILL_MANAGED)) return strf("'%s' is not managed by bgreview (/bgreview:adopt %s)", skill, skill);
    if (state & SKILL_PINNED) return strf("'%s' is pinned", skill);
    if ((why = tree_load(r, skill, &t))) {
        char *full = strf("'%s' cannot be merged: %s", skill, why);
        free(why);
        why = full;
    } else if (has_own_settings(tree_find(&t, "SKILL.md")->data)) {
        why = strf("'%s' runs commands or has invocation settings of its own", skill);
    }
    tree_free(&t);
    return why;
}

char **library_candidates(const roots *r, size_t *n) {
    size_t i, all, k = 0;
    char **names = plat_list(r->skills_dir, &all);
    for (i = 0; i < all; i++) {
        char *why = library_unmergeable(r, names[i]);
        if (why) free(names[i]);
        else names[k++] = names[i];
        free(why);
    }
    *n = k;
    return names;
}

/* ---- commands ---- */

typedef struct {
    char *line[10];
    size_t n;
} recent_ctx;

static void recent(void *vctx, const jval *v) {
    recent_ctx *x = vctx;
    char **slot;
    if (!json_get(v, "files")) return;
    slot = &x->line[x->n++ % 10];
    free(*slot);
    *slot = strf("  [%s] %s %s\n", json_str(v, "id", ""), json_str(v, "time", ""), json_str(v, "note", ""));
}

char *library_text(const roots *r) {
    recent_ctx x = {{0}, 0};
    size_t i, n, shown = 0;
    char **names = plat_list(r->skills_dir, &n);
    buf b = {0};
    buf_printf(&b, "Skills in %s:\n", r->skills_dir);
    for (i = 0; i < n; i++) {
        char *bad = name_problem(r, names[i]);
        if (!bad) {
            int state = library_state(r, names[i]);
            skill_tree t;
            char *why = tree_load(r, names[i], &t);
            const skill_file *f = tree_find(&t, "SKILL.md");
            buf_printf(&b, "  %s: %s%s, SKILL.md %.1f KB, %u other file(s)", names[i],
                       state & SKILL_MANAGED ? "managed" : "yours, left alone", state & SKILL_PINNED ? ", pinned" : "",
                       f ? (double)f->n / 1024 : 0.0, (unsigned)(t.n ? t.n - 1 : 0));
            if (why) buf_printf(&b, " (%s)", why);
            buf_puts(&b, "\n");
            free(why);
            tree_free(&t);
            shown++;
        }
        free(bad);
        free(names[i]);
    }
    free(names);
    if (!shown) buf_puts(&b, "  none\n");
    buf_puts(&b, "Only managed skills can be merged: /bgreview:adopt, pin, unpin <name>, then /bgreview:tidy.\n");
    each_entry(r, recent, &x);
    if (x.n) buf_puts(&b, "Latest skill changes (undo one with /bgreview:rollback <id>):\n");
    for (i = 0; i < 10; i++) {
        char *line = x.line[(x.n + 9 - i) % 10]; /* newest first */
        if (line) buf_puts(&b, line);
    }
    for (i = 0; i < 10; i++) free(x.line[i]);
    return buf_take(&b);
}

char *library_mark(const roots *r, const char *op, const char *skill) {
    char *why = name_problem(r, skill), *out;
    void *lock;
    buf b = {0};
    if (!why && strcmp(op, "adopt") == 0) {
        skill_tree t;
        why = tree_load(r, skill, &t);
        tree_free(&t);
    }
    if (why) {
        out = strf("Not done: %s.\n", why);
        free(why);
        return out;
    }
    if (!(lock = library_lock(r))) return xstrdup("Not done: another change is being written.\n");
    entry_head(&b, "-", op, r->skills_dir);
    buf_puts(&b, ", \"skill\": ");
    json_quote(&b, skill);
    buf_puts(&b, "}");
    if (!ledger_append(r, b.p)) out = xstrdup("Not done: cannot write the ledger.\n");
    else if (strcmp(op, "adopt") == 0) out = strf("'%s' is now managed: /bgreview:tidy may propose merging it.\n", skill);
    else if (strcmp(op, "pin") == 0) out = strf("'%s' is pinned: it will not be merged.\n", skill);
    else out = strf("'%s' is no longer pinned.\n", skill);
    plat_unlock(lock);
    buf_free(&b);
    return out;
}

char *library_rollback(const roots *r, const char *id) {
    jval *v = *id ? entry_by_id(r, id) : NULL;
    const jval *files = json_get(v, "files"), *f;
    char *why = NULL, *out, *undo = NULL, *note;
    roots at = *r;
    edit *e = NULL;
    size_t n = 0;
    if (!v) return xstrdup("No skill change has that id. /bgreview:skills lists the latest ones.\n");
    at.skills_dir = (char *)json_str(v, "root", "");
    for (f = files ? files->child : NULL; f && !why; f = f->next) {
        const char *before = json_str(f, "before", "");
        e = xrealloc(e, (n + 1) * sizeof *e);
        memset(&e[n], 0, sizeof *e);
        e[n].path = xstrdup(json_str(f, "path", ""));
        e[n].expect = xstrdup(json_str(f, "after", ""));
        if (*before) {
            char *kept = strf("%s/archive/%s/%s", r->data_dir, id, e[n].path);
            char *h = hash_of(kept, &e[n].data, &e[n].n);
            if (!h || strcmp(h, before) != 0) why = strf("the archived copy of %s is missing or damaged", e[n].path);
            free(h);
            e[n].like = kept;
        }
        n++;
    }
    note = strf("undo [%s] %s", id, json_str(v, "note", ""));
    if (!why) why = library_commit(&at, "rollback", note, e, n, &undo);
    if (why) out = strf("[%s] NOT undone: %s. Nothing was changed.\n", id, why);
    else out = strf("[%s] undone: %s\nTo redo it: /bgreview:rollback %s\n", id, json_str(v, "note", ""), undo);
    edits_free(e, n);
    free(note);
    free(undo);
    free(why);
    json_free(v);
    return out;
}
