/* bgreview: background memory/skill review for Claude Code.
 *
 *   hook prompt|stop|start   Claude Code hooks (payload on stdin)
 *   worker <run-dir>         detached: runs a read-only reviewer, then stores its proposals
 *   tidy <run-dir>           detached: the same for merging skills
 *   guard                    the reviewer's own PreToolUse hook: denies everything but reads
 *   status | pending | show | skills  for a terminal; approving is only possible with /bgreview:apply
 */
#define _CRT_SECURE_NO_WARNINGS
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "changes.h"
#include "library.h"
#include "merge.h"
#include "review.h"

/* ---- configuration ---- */

/* BGREVIEW_<KEY> wins over the plugin option of the same name. */
static const char *opt(const char *key, const char *dflt) {
    static const char *const prefix[] = {"BGREVIEW_", "CLAUDE_PLUGIN_OPTION_"};
    int i;
    for (i = 0; i < 2; i++) {
        char *name = strf("%s%s", prefix[i], key);
        const char *v = getenv(name);
        free(name);
        if (v && *v) return v;
    }
    return dflt;
}

static int opt_int(const char *key, int dflt) {
    const char *v = opt(key, NULL);
    char *end;
    long n;
    if (!v) return dflt;
    n = strtol(v, &end, 10);
    return end == v || n < 0 || n > 1000000 ? dflt : (int)n;
}

static int opt_bool(const char *key, int dflt) {
    const char *v = opt(key, NULL);
    return v ? strcmp(v, "true") == 0 || strcmp(v, "1") == 0 : dflt;
}

/* "auto" writes directly, "ask" queues for approval, "off" disables. Unknown values queue. */
static const char *mode_of(const char *key, const char *dflt) {
    const char *v = opt(key, dflt);
    return strcmp(v, "auto") == 0 || strcmp(v, "off") == 0 ? v : "ask";
}

static char *slashes(char *s) {
    char *p;
    size_t n;
    for (p = s; *p; p++)
        if (*p == '\\') *p = '/';
    n = strlen(s);
    if (n > 1 && s[n - 1] == '/' && s[n - 2] != ':') s[n - 1] = 0;
    return s;
}

static char *home_dir(void) {
    const char *h = getenv("HOME");
#ifdef _WIN32
    const char *u = getenv("USERPROFILE");
    if (u && *u) h = u;
#endif
    return slashes(xstrdup(h && *h ? h : "."));
}

static char *config_dir(void) {
    const char *c = getenv("CLAUDE_CONFIG_DIR");
    char *h, *r;
    if (c && *c) return slashes(xstrdup(c));
    h = home_dir();
    r = strf("%s/.claude", h);
    free(h);
    return r;
}

static char *dirname_of(const char *path) {
    char *p = slashes(xstrdup(path)), *s = strrchr(p, '/');
    if (s) *s = 0;
    return p;
}

/* Main checkout of the repository holding dir (worktrees share one memory), or dir itself. */
static char *project_root(const char *dir) {
    char *p = slashes(xstrdup(dir)), *s;
    for (;;) {
        char *git = strf("%s/.git", p), *text;
        if (plat_is_dir(git)) {
            free(git);
            return p;
        }
        text = read_file(git, NULL);
        free(git);
        if (text && strncmp(text, "gitdir: ", 8) == 0) {
            char *mark = strstr(slashes(text), "/.git/worktrees/");
            if (mark) {
                *mark = 0;
                s = xstrdup(text + 8);
                free(text);
                free(p);
                return s;
            }
            free(text);
            return p;
        }
        free(text);
        s = strrchr(p, '/');
        if (!s || s == p) break;
        *s = 0;
    }
    free(p);
    return slashes(xstrdup(dir));
}

static char *memory_dir_for(const char *transcript, const char *project) {
    const char *set = opt("MEMORY_DIR", NULL);
    char *cfg = config_dir(), *path = strf("%s/settings.json", cfg), *text, *r = NULL;
    size_t len;
    if (!set && (text = read_file(path, &len))) {
        jval *s = json_parse(text, len);
        const char *v = json_str(s, "autoMemoryDirectory", NULL);
        if (v && *v) {
            char *h = home_dir();
            r = v[0] == '~' && (v[1] == '/' || v[1] == '\\') ? strf("%s/%s", h, v + 2) : xstrdup(v);
            free(h);
        }
        json_free(s);
        free(text);
    }
    if (set) r = xstrdup(set);
    if (!r) {
        char *root = project_root(project), *own = dirname_of(transcript), *s, *slug;
        char *here = slashes(xstrdup(project));
        int at_root = strcmp(root, here) == 0;
        buf b = {0};
        for (s = root; *s; s++) {
            unsigned char c = (unsigned char)*s;
            if ((c & 0xC0) == 0x80) continue; /* one '-' per character */
            buf_add(&b, isalnum(c) && c < 0x80 ? s : "-", 1);
            if (c >= 0xF0) buf_puts(&b, "-"); /* surrogate pair in Claude's own encoding */
        }
        slug = buf_take(&b);
        r = strf("%s/projects/%s/memory", cfg, slug);
        /* Long names get a hash suffix, and outside git the transcript directory is the project's own. */
        if (strlen(slug) > 200 || at_root) {
            free(r);
            r = strf("%s/memory", own);
        }
        free(here);
        free(slug);
        free(root);
        free(own);
    }
    free(path);
    free(cfg);
    return slashes(r);
}

static roots make_roots(const char *transcript, const char *project) {
    const char *data = getenv("CLAUDE_PLUGIN_DATA"), *skills = opt("SKILLS_DIR", NULL);
    char *cfg = config_dir();
    roots r;
    if (getenv("BGREVIEW_DATA_DIR")) data = getenv("BGREVIEW_DATA_DIR");
    r.data_dir = data && *data ? slashes(xstrdup(data)) : strf("%s/plugins/data/bgreview", cfg);
    r.skills_dir = skills ? slashes(xstrdup(skills)) : strf("%s/skills", cfg);
    r.memory_dir = transcript ? memory_dir_for(transcript, project) : xstrdup("");
    free(cfg);
    return r;
}

/* In a terminal there is no CLAUDE_PLUGIN_DATA; the directory is named bgreview-<marketplace>. */
static void find_data_dir(roots *r) {
    char *cfg = config_dir(), *base = strf("%s/plugins/data", cfg), *hit = NULL;
    size_t i, n;
    char **names = plat_list(base, &n);
    for (i = 0; i < n; i++) {
        char *log = strf("%s/%s/bgreview.log", base, names[i]);
        if (strncmp(names[i], "bgreview", 8) == 0 && (!hit || plat_exists(log))) {
            free(hit);
            hit = strf("%s/%s", base, names[i]);
        }
        free(log);
        free(names[i]);
    }
    free(names);
    if (hit) {
        free(r->data_dir);
        r->data_dir = hit;
    }
    free(base);
    free(cfg);
}

/* ---- small helpers ---- */

static void log_line(const roots *r, const char *sid, const char *text) {
    char stamp[32], *path = strf("%s/bgreview.log", r->data_dir), *line;
    time_t now = time(NULL);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", localtime(&now));
    line = strf("%s [%.8s] %s\n", stamp, sid, text);
    append_file(path, line);
    free(line);
    free(path);
}

static char *read_stdin(size_t *len) {
    buf b = {0};
    char t[8192];
    size_t n;
    while ((n = fread(t, 1, sizeof t, stdin)) > 0) buf_add(&b, t, n);
    *len = b.n;
    return buf_take(&b);
}

static void kv(buf *b, const char *k, const char *v) {
    buf_puts(b, b->n ? ",\n  " : "{\n  ");
    json_quote(b, k);
    buf_puts(b, ": ");
    json_quote(b, v ? v : "");
}

static jval *read_json(const char *path) {
    size_t len;
    char *text = read_file(path, &len);
    jval *v = text ? json_parse(text, len) : NULL;
    free(text);
    return v;
}

static char *state_path(const roots *r, const char *sid) { return strf("%s/state/%s.json", r->data_dir, sid); }

static void load_state(const roots *r, const char *sid, counters *c) {
    char *path = state_path(r, sid);
    jval *v = read_json(path);
    memset(c, 0, sizeof *c);
    c->turns = (int)json_num(v, "turns", 0);
    c->iters = (int)json_num(v, "iters", 0);
    c->offset = (long long)json_num(v, "offset", 0);
    c->refine = json_true(v, "refine");
    c->focus = xstrdup(json_str(v, "focus", ""));
    snprintf(c->last_id, sizeof c->last_id, "%s", json_str(v, "last_id", ""));
    json_free(v);
    free(path);
}

static void save_state(const roots *r, const char *sid, const counters *c) {
    char *path = state_path(r, sid);
    buf b = {0};
    buf_printf(&b, "{\"turns\": %d, \"iters\": %d, \"offset\": %lld, \"refine\": %s, \"last_id\": ", c->turns, c->iters,
               c->offset, c->refine ? "true" : "false");
    json_quote(&b, c->last_id);
    buf_puts(&b, ", \"focus\": ");
    json_quote(&b, c->focus ? c->focus : "");
    buf_puts(&b, "}\n");
    write_file(path, b.p, b.n);
    buf_free(&b);
    free(path);
}

static void make_dirs(const roots *r) {
    static const char *const sub[] = {"state", "locks", "runs", "notices"};
    size_t i;
    for (i = 0; i < 4; i++) {
        char *d = strf("%s/%s", r->data_dir, sub[i]);
        plat_mkdirs(d);
        free(d);
    }
}

/* ---- when to merge by itself ---- */

/* <data>/tidy.json: {"at": last finished run, "tried": last start, "skills": [names that were already looked at]} */
static void tidy_save(const roots *r, double at, double tried, const jval *known, char **names, size_t n,
                      const jval *merges) {
    char *path = strf("%s/tidy.json", r->data_dir);
    const jval *v;
    const char *sep = "";
    buf b = {0};
    size_t i;
    buf_printf(&b, "{\"at\": %.0f, \"tried\": %.0f, \"skills\": [", at, tried);
    for (v = known && known->type == J_ARR ? known->child : NULL; v; v = v->next, sep = ", ") {
        buf_puts(&b, sep);
        json_quote(&b, v->type == J_STR ? v->str : "");
    }
    for (i = 0; i < n; i++, sep = ", ") {
        buf_puts(&b, sep);
        json_quote(&b, names[i]);
    }
    for (v = merges && merges->type == J_ARR ? merges->child : NULL; v; v = v->next, sep = ", ") {
        buf_puts(&b, sep);
        json_quote(&b, json_str(v, "into", ""));
    }
    buf_puts(&b, "]}\n");
    write_file(path, b.p, b.n);
    buf_free(&b);
    free(path);
}

static int tidy_days(void) {
    return opt_bool("ENABLED", 1) && strcmp(mode_of("SKILL_MODE", "ask"), "off") != 0 ? opt_int("TIDY_DAYS", 7) : 0;
}

/* Skills that may be merged and were not there at the last run. Merged skills and the ones a run has left
 * alone or the user has brought back are not new. */
static int tidy_new_skills(const roots *r, const jval *known) {
    size_t i, n;
    int fresh = 0;
    char **names = plat_list(r->skills_dir, &n);
    for (i = 0; i < n; i++) {
        const jval *v = known && known->type == J_ARR ? known->child : NULL;
        while (v && (v->type != J_STR || strcmp(v->str, names[i]) != 0)) v = v->next;
        if (!v) {
            char *why = library_unmergeable(r, names[i]);
            if (!why) fresh++;
            free(why);
        }
        free(names[i]);
    }
    free(names);
    return fresh;
}

/* Enough days since the last run, and enough new skills to make another one worth its cost. A run that failed
 * is tried again after a day. The first call only notes what is there. */
static int tidy_due(const roots *r) {
    char *path = strf("%s/tidy.json", r->data_dir), *text = read_file(path, NULL);
    jval *v = text ? json_parse(text, strlen(text)) : NULL;
    double now = (double)time(NULL);
    int days = tidy_days(), due = 0;
    if (days <= 0) {
    } else if (v) {
        due = now - json_num(v, "at", 0) >= days * 86400.0 && now - json_num(v, "tried", 0) >= 86400.0 &&
              tidy_new_skills(r, json_get(v, "skills")) >= opt_int("TIDY_MIN_NEW", 3);
    } else if (text || !plat_exists(path)) { /* not when it is only unreadable for a moment */
        size_t n;
        char **names = library_candidates(r, &n);
        tidy_save(r, now, 0, NULL, names, n, NULL);
        while (n) free(names[--n]);
        free(names);
    }
    json_free(v);
    free(text);
    free(path);
    return due;
}

static void tidy_status(const roots *r, buf *b) {
    char *path = strf("%s/tidy.json", r->data_dir), day[32];
    jval *v = read_json(path);
    int days = tidy_days();
    time_t at = (time_t)json_num(v, "at", 0);
    if (days <= 0) {
        buf_puts(b, "  merging: only on /bgreview:tidy\n");
    } else {
        buf_printf(b, "  merging: every %d day(s), once %d skills are new", days, opt_int("TIDY_MIN_NEW", 3));
        if (v && at > 0) {
            strftime(day, sizeof day, "%Y-%m-%d", localtime(&at));
            buf_printf(b, " (%d now, counting since %s)", tidy_new_skills(r, json_get(v, "skills")), day);
        }
        buf_puts(b, "\n");
    }
    json_free(v);
    free(path);
}

static char *status_text(const roots *r) {
    char *path = strf("%s/bgreview.log", r->data_dir), *log = read_file(path, NULL), *p;
    const char *model = opt("MODEL", "");
    buf b = {0};
    int lines = 0;
    buf_printf(&b, "bgreview: %s\n  memory: %s, every %d user turns\n  skills: %s, every %d tool-calling steps\n",
               opt_bool("ENABLED", 1) ? "on" : "off", mode_of("MEMORY_MODE", "auto"), opt_int("MEMORY_INTERVAL", 10),
               mode_of("SKILL_MODE", "ask"), opt_int("SKILL_INTERVAL", 10));
    tidy_status(r, &b);
    buf_printf(&b, "  reviewer: %s\n  data: %s\n  pending changes: %u\n",
               *model ? model : "same model as the session (forked)", r->data_dir, (unsigned)pending_count(r));
    if (log && *log) {
        for (p = log + strlen(log) - 1; p > log; p--)
            if (p[-1] == '\n' && ++lines == 8) break;
        buf_printf(&b, "Recent reviews:\n%s", p);
    }
    free(log);
    free(path);
    return buf_take(&b);
}

/* ---- hooks ---- */

#define ANY_SESSION "any" /* notices for whichever session comes first */

static void take_notice(const roots *r, const char *name, buf *b) {
    char *path = strf("%s/notices/%s.txt", r->data_dir, name), *mine = strf("%s.%u", path, plat_pid());
    char *text = plat_replace(path, mine) ? read_file(mine, NULL) : NULL;
    if (text) buf_puts(b, text);
    remove(mine);
    free(text);
    free(mine);
    free(path);
}

/* Shows finished reviews to the user and tells Claude which notes changed under it. */
static void emit_notice(const roots *r, const char *sid, const char *event) {
    buf all = {0};
    char *text;
    take_notice(r, sid, &all);
    take_notice(r, ANY_SESSION, &all);
    text = buf_take(&all);
    if (*text) {
        buf b = {0};
        char *ctx;
        text[utf8_cut(text, 4000)] = 0;
        ctx = strf("The bgreview plugin ran in the background and reported:\n%s", text);
        buf_puts(&b, "{\"systemMessage\": ");
        json_quote(&b, text);
        buf_printf(&b, ", \"hookSpecificOutput\": {\"hookEventName\": \"%s\", \"additionalContext\": ", event);
        json_quote(&b, ctx);
        buf_puts(&b, "}}\n");
        fwrite(b.p, 1, b.n, stdout);
        buf_free(&b);
        free(ctx);
    }
    free(text);
}

static void block_with(const char *text) {
    buf b = {0};
    buf_puts(&b, "{\"decision\": \"block\", \"suppressOriginalPrompt\": true, \"reason\": ");
    json_quote(&b, text);
    buf_puts(&b, "}\n");
    fwrite(b.p, 1, b.n, stdout);
    buf_free(&b);
}

static void run_job(const roots *r, const char *sid, const char *mode, const jval *in, const char *transcript,
                    const char *project, const char *scope, const char *explicit, const char *focus) {
    char *run = strf("%s/runs/%s-%s-%lld", r->data_dir, mode, sid, (long long)time(NULL)), *path, *self = plat_self();
    char *cfg = config_dir();
    const jval *effort = json_get(in, "effort");
    buf b = {0};
    kv(&b, "session", sid);
    kv(&b, "transcript", transcript);
    kv(&b, "project", project);
    kv(&b, "config_dir", cfg);
    kv(&b, "memory_dir", r->memory_dir);
    kv(&b, "skills_dir", r->skills_dir);
    kv(&b, "data_dir", r->data_dir);
    kv(&b, "effort", effort && effort->type == J_STR ? effort->str : json_str(effort, "level", ""));
    kv(&b, "scope", scope);
    kv(&b, "explicit", explicit);
    kv(&b, "focus", focus);
    buf_puts(&b, "\n}\n");
    plat_mkdirs(run);
    path = strf("%s/job.json", run);
    if (self && write_file(path, b.p, b.n)) {
        char *argv[4];
        argv[0] = self;
        argv[1] = (char *)mode;
        argv[2] = run;
        argv[3] = NULL;
        if (!plat_spawn_detached(argv)) log_line(r, sid, "could not start the review worker");
    }
    buf_free(&b);
    free(cfg);
    free(path);
    free(self);
    free(run);
}

/* explicit: "1" when the user asked for it, "" when it was due. */
static char *start_tidy(const roots *r, const char *sid, const jval *in, const char *transcript, const char *project,
                        const char *explicit, const char *focus) {
    char *lock_path = strf("%s/locks/tidy.lock", r->data_dir), *text, **names;
    void *lock = plat_lock(lock_path);
    size_t n, waiting = pending_merges(r);
    free(lock_path);
    if (!lock) return xstrdup("Already looking for skills to merge.\n");
    plat_unlock(lock);
    if (waiting)
        return strf("%u proposed merge(s) still wait for you. Approve or drop them first: /bgreview:pending\n", (unsigned)waiting);
    names = library_candidates(r, &n);
    if (n < 2) {
        char *list = library_text(r);
        text = strf("Nothing to merge: %u skill(s) may be merged, two are needed.\n%s", (unsigned)n, list);
        free(list);
    } else {
        run_job(r, sid, "tidy", in, transcript, project, "tidy", explicit, focus);
        text = strf("Looking for skills to merge among %u, in the background. %s The result "
                    "appears with one of your next messages.\n", (unsigned)n,
                    strcmp(mode_of("SKILL_MODE", "ask"), "auto") == 0
                        ? "Sound merges are written directly and can be undone."
                        : "Nothing is changed until you approve.");
    }
    while (n) free(names[--n]);
    free(names);
    return text;
}

/* Commands the user types are answered here, without a model turn. Approval therefore only ever
 * comes from a prompt, not from something Claude decided to run. */
static int user_command(const roots *r, const char *sid, const jval *in, const char *transcript, const char *project,
                        counters *c) {
    const char *prompt = json_str(in, "prompt", ""), *p = prompt + strspn(prompt, " \t\r\n"), *arg;
    char name[16] = "", *text;
    size_t n;
    if (strncmp(p, "/bgreview:", 10) != 0) return 0;
    p += 10;
    n = strcspn(p, " \t\r\n");
    if (n >= sizeof name) return 0;
    memcpy(name, p, n);
    arg = p + n + strspn(p + n, " \t\r\n");
    if (strcmp(name, "refine") == 0) {
        c->refine = 1;
        free(c->focus);
        c->focus = xstrdup(arg);
        return 0; /* the turn runs; the review starts when it ends */
    }
    if (strcmp(name, "pending") == 0) text = pending_list(r, 1);
    else if (strcmp(name, "apply") == 0) text = pending_decide(r, arg, 1);
    else if (strcmp(name, "reject") == 0) text = pending_decide(r, arg, 0);
    else if (strcmp(name, "status") == 0) text = status_text(r);
    else if (strcmp(name, "skills") == 0) text = library_text(r);
    else if (strcmp(name, "tidy") == 0) text = start_tidy(r, sid, in, transcript, project, "1", arg);
    else if (strcmp(name, "adopt") == 0 || strcmp(name, "pin") == 0 || strcmp(name, "unpin") == 0 ||
             strcmp(name, "rollback") == 0) {
        char *word = xstrdup(arg);
        word[strcspn(word, " \t\r\n")] = 0;
        text = strcmp(name, "rollback") == 0 ? library_rollback(r, word) : library_mark(r, name, word);
        free(word);
    } else return 0;
    if (strlen(text) > 9000) {
        text[utf8_cut(text, 9000)] = 0;
        n = strlen(text);
        text = xrealloc(text, n + 64);
        strcpy(text + n, "\n[cut: run `bgreview show` for everything]");
    }
    block_with(text);
    free(text);
    return 1;
}

static int cmd_hook(const char *event) {
    size_t len;
    char *text = read_stdin(&len);
    jval *in = json_parse(text, len);
    const char *sid = json_str(in, "session_id", ""), *transcript = json_str(in, "transcript_path", "");
    const char *project = getenv("CLAUDE_PROJECT_DIR"), *entry = getenv("CLAUDE_CODE_ENTRYPOINT");
    char *lock_path, *cancel;
    counters c;
    roots r;
    void *lock;
    free(text);
    /* Never inside a review, a subagent, or (by default) a scripted `claude -p` run. */
    if (getenv("BGREVIEW_CHILD") || !*sid || sid[strspn(sid, "0123456789abcdefABCDEF-")] || !*transcript ||
        json_get(in, "agent_id"))
        return 0;
    if (entry && strncmp(entry, "sdk-", 4) == 0 && !opt_bool("HEADLESS", 0)) return 0;
    if (!project || !*project) project = json_str(in, "cwd", ".");
    r = make_roots(transcript, project);
    make_dirs(&r);
    library_recover(&r);
    load_state(&r, sid, &c);
    lock_path = strf("%s/locks/%s.lock", r.data_dir, sid);
    cancel = strf("%s/locks/%s.cancel", r.data_dir, sid);

    if (strcmp(event, "prompt") == 0) {
        if (!user_command(&r, sid, in, transcript, project, &c)) {
            c.turns++;
            if (opt_bool("PREEMPT", 0) && plat_exists(lock_path)) write_file(cancel, "", 0);
            emit_notice(&r, sid, "UserPromptSubmit");
        }
        save_state(&r, sid, &c);
    } else if (strcmp(event, "start") == 0) {
        emit_notice(&r, sid, "SessionStart");
    } else if (strcmp(event, "stop") == 0) {
        int mem_on = strcmp(mode_of("MEMORY_MODE", "auto"), "off") != 0;
        int skill_on = strcmp(mode_of("SKILL_MODE", "ask"), "off") != 0;
        int mem_every = opt_int("MEMORY_INTERVAL", 10), skill_every = opt_int("SKILL_INTERVAL", 10);
        const char *no_mem = getenv("CLAUDE_CODE_DISABLE_AUTO_MEMORY");
        int memory, skills;
        if (no_mem && strcmp(no_mem, "1") == 0) mem_on = 0;
        scan_transcript(transcript, r.memory_dir, &c);
        memory = mem_on && (c.refine || (opt_bool("ENABLED", 1) && mem_every > 0 && c.turns >= mem_every));
        skills = skill_on && (c.refine || (opt_bool("ENABLED", 1) && skill_every > 0 && c.iters >= skill_every));
        /* One review per session at a time; a review that cannot start now stays due. */
        if ((memory || skills) && (lock = plat_lock(lock_path))) {
            plat_unlock(lock);
            run_job(&r, sid, "worker", in, transcript, project, memory && skills ? "memory+skills" : memory ? "memory" : "skills",
                    c.refine ? "1" : "", c.refine ? c.focus : "");
            if (memory) c.turns = 0;
            if (skills) c.iters = 0;
            c.refine = 0;
            *c.focus = 0;
        }
        save_state(&r, sid, &c);
        if (tidy_due(&r)) free(start_tidy(&r, sid, in, transcript, project, "", ""));
    }
    return 0;
}

/* ---- guard ---- */

/* Only ever denies. Reads fall through to the normal permission rules. Exit 2 blocks the call. */
static int cmd_guard(void) {
    size_t len;
    char *text = read_stdin(&len);
    jval *in = json_parse(text, len);
    const char *tool = json_str(in, "tool_name", "");
    if (strcmp(tool, "Read") == 0 || strcmp(tool, "Grep") == 0 || strcmp(tool, "Glob") == 0) return 0;
    fprintf(stderr, "Background review is read-only: %s is denied. Use Read, Grep or Glob, and put changes in the "
                    "final JSON. Do not retry %s.\n", *tool ? tool : "this call", *tool ? tool : "it");
    return 2;
}

/* ---- worker ---- */

/* C:/Users/x -> //c/Users/x, the absolute form in permission rules. */
static char *rule_path(const char *p) {
    if (isalpha((unsigned char)p[0]) && p[1] == ':') return strf("//%c%s", tolower((unsigned char)p[0]), p + 2);
    return strf("/%s", p);
}

static char *child_settings(const char *memory_dir, const char *skills_dir) {
    char *self = plat_self(), *m = rule_path(memory_dir), *s = rule_path(skills_dir);
    char *rm = strf("Read(%s/**)", m), *rs = strf("Read(%s/**)", s);
    buf b = {0};
    buf_puts(&b, "{\"permissions\": {\"allow\": [");
    json_quote(&b, rm);
    buf_puts(&b, ", ");
    json_quote(&b, rs);
    buf_puts(&b, "]},\n \"hooks\": {\"PreToolUse\": [{\"matcher\": \"\", \"hooks\": [{\"type\": \"command\", \"command\": ");
    json_quote(&b, self ? self : "");
    buf_puts(&b, ", \"args\": [\"guard\"], \"timeout\": 20, \"onFailure\": \"block\"}]}]}}\n");
    free(self);
    free(m);
    free(s);
    free(rm);
    free(rs);
    return buf_take(&b);
}

static char *claude_exe(void) {
    const char *set = opt("CLAUDE_BIN", NULL), *own = getenv("CLAUDE_CODE_EXECPATH");
    if (set) return xstrdup(set);
    if (own && *own && plat_exists(own)) return xstrdup(own);
    return plat_find_exe("claude");
}

/* Stores the proposals and writes the report. Returns how many were applied or queued. */
static int store_changes(const roots *r, const char *sid, const jval *answer, int memory, int skills, buf *report) {
    const jval *list = json_get(answer, "changes"), *c, *prev;
    int applied = 0, queued = 0, refused = 0;
    buf lines = {0};
    for (c = list && list->type == J_ARR ? list->child : NULL; c; c = c->next) {
        const char *kind = json_str(c, "kind", "");
        int mem = strcmp(kind, "memory") == 0, later = 0;
        const char *mode = mem ? mode_of("MEMORY_MODE", "auto") : mode_of("SKILL_MODE", "ask");
        char *label = change_label(c), *why = NULL, *id;
        if (applied + queued + refused >= 20) {
            free(label);
            break;
        }
        if (mem ? !memory : !skills) {
            why = xstrdup("outside this review's scope");
        } else if (strcmp(mode, "auto") == 0) {
            char *undo = NULL;
            if (!(why = change_apply(r, c, 0, &undo))) {
                applied++;
                buf_printf(&lines, "  saved: %s", label);
                if (undo) buf_printf(&lines, " (undo: /bgreview:rollback %s)", undo);
                buf_puts(&lines, "\n");
                free(undo);
            } else {
                /* A sound change that could not be written must not be lost: the user can apply it later. */
                char *unsound = change_apply(r, c, 1, NULL);
                if (!unsound && (id = pending_add(r, c))) {
                    char *msg = strf("queued %s: %s", label, why);
                    log_line(r, sid, msg);
                    queued++;
                    buf_printf(&lines, "  waiting for approval [%s]: %s, could not be written now: %s\n", id, label, why);
                    free(msg);
                    free(id);
                    free(why);
                    why = NULL;
                }
                free(unsound);
            }
        } else {
            /* A change that builds on an earlier one in this list can only be checked when applied. */
            for (prev = list->child; prev != c; prev = prev->next)
                if (strcmp(json_str(prev, "path", ""), json_str(c, "path", "")) == 0) later = 1;
            if (later || !(why = change_apply(r, c, 1, NULL))) {
                if ((id = pending_add(r, c))) {
                    queued++;
                    buf_printf(&lines, "  waiting for approval [%s]: %s\n", id, label);
                    free(id);
                } else {
                    why = xstrdup("could not be queued");
                }
            }
        }
        if (why) {
            char *msg = strf("refused %s: %s", label, why);
            log_line(r, sid, msg);
            refused++;
            free(msg);
        }
        free(why);
        free(label);
    }
    if (applied || queued) {
        const char *sum = json_str(answer, "summary", "");
        buf_printf(report, "Background review: %.*s\n%s", (int)utf8_cut(sum, 400), sum, lines.p);
        if (queued) buf_puts(report, "Look: /bgreview:pending   Approve: /bgreview:apply <id|all>   Drop: /bgreview:reject <id|all>\n");
    }
    buf_free(&lines);
    return applied + queued;
}

typedef struct {
    const char *run, *sid, *project, *effort, *model, *cancel, *key; /* key: the member the answer must have */
    int fork, turns, timeout;
    char *msg;              /* why there is no answer, or NULL */
    jval *result, *answer;
    int cancelled;
    double prior; /* cost the forked session brought along */
} reviewer;

/* Runs the read-only reviewer to its end. */
static void ask_claude(const roots *r, reviewer *w, const char *input) {
    char *in_path = strf("%s/prompt.txt", w->run), *out_path = strf("%s/out.json", w->run);
    char *err_path = strf("%s/err.txt", w->run), *set_path = strf("%s/settings.json", w->run);
    char *exe = claude_exe(), *turns = strf("%d", w->turns), *settings = child_settings(r->memory_dir, r->skills_dir);
    char *out, *argv[32];
    size_t len = 0;
    int n = 0, rc;
    write_file(in_path, input, strlen(input));
    write_file(set_path, settings, strlen(settings));
    argv[n++] = exe;
    argv[n++] = "-p";
    if (w->fork) {
        argv[n++] = "--resume";
        argv[n++] = (char *)w->sid;
        argv[n++] = "--fork-session";
    } else {
        argv[n++] = "--tools";
        argv[n++] = "Read,Grep,Glob";
    }
    if (*w->effort) {
        argv[n++] = "--effort";
        argv[n++] = (char *)w->effort;
    }
    if (w->model) {
        argv[n++] = "--model";
        argv[n++] = (char *)w->model;
    }
    argv[n++] = "--strict-mcp-config";
    argv[n++] = "--no-session-persistence";
    argv[n++] = "--permission-mode";
    argv[n++] = "dontAsk";
    argv[n++] = "--settings";
    argv[n++] = set_path;
    argv[n++] = "--max-turns";
    argv[n++] = turns;
    argv[n++] = "--max-budget-usd";
    argv[n++] = (char *)opt("MAX_BUDGET_USD", "1");
    argv[n++] = "--output-format";
    argv[n++] = "json";
    argv[n] = NULL;

    plat_setenv("BGREVIEW_CHILD", "1");
    rc = exe ? plat_run(argv, w->project, in_path, out_path, err_path, w->timeout, w->cancel) : RUN_SPAWN_FAILED;
    remove(w->cancel);
    w->cancelled = rc == RUN_CANCELLED;

    out = read_file(out_path, &len);
    if (out) w->result = json_parse(out, len);
    if (rc == RUN_SPAWN_FAILED) w->msg = xstrdup("could not start claude");
    else if (rc == RUN_TIMEOUT) w->msg = xstrdup("timed out");
    else if (rc == RUN_CANCELLED) w->msg = xstrdup("cancelled by a new prompt");
    else if (!w->result) w->msg = strf("claude exited with %d and no result", rc);
    else if (json_true(w->result, "is_error") || strcmp(json_str(w->result, "subtype", ""), "success") != 0)
        w->msg = strf("claude failed: %s %.200s", json_str(w->result, "subtype", "?"), json_str(w->result, "result", ""));
    else if (!(w->answer = extract_json(json_str(w->result, "result", ""), w->key)))
        w->msg = xstrdup("the reviewer's answer had no change list");
    free(out);
    free(settings);
    free(turns);
    free(exe);
    free(set_path);
    free(err_path);
    free(out_path);
    free(in_path);
}

static void log_run(const roots *r, const reviewer *w, const char *what, const char *model, const char *msg) {
    const jval *usage = json_get(w->result, "usage");
    double cost = json_num(w->result, "total_cost_usd", 0);
    if (w->fork && cost >= w->prior) cost -= w->prior;
    char *line = strf("%s model=%s cost=$%.4f in=%.0f cache_read=%.0f cache_write=%.0f out=%.0f turns=%.0f: %s", what, model,
                      cost, json_num(usage, "input_tokens", 0),
                      json_num(usage, "cache_read_input_tokens", 0), json_num(usage, "cache_creation_input_tokens", 0),
                      json_num(usage, "output_tokens", 0), json_num(w->result, "num_turns", 0), msg);
    char *p;
    for (p = line; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';
    log_line(r, w->sid, line);
    free(line);
}

static void add_notice(const roots *r, const char *sid, const char *text) {
    char *path = strf("%s/notices/%s.txt", r->data_dir, sid);
    append_file(path, text);
    free(path);
}

static roots job_roots(const jval *job) {
    roots r;
    r.memory_dir = xstrdup(json_str(job, "memory_dir", ""));
    r.skills_dir = xstrdup(json_str(job, "skills_dir", ""));
    r.data_dir = xstrdup(json_str(job, "data_dir", ""));
    return r;
}

static int cmd_worker(const char *run) {
    char *job_path = strf("%s/job.json", run), *lock_path, *cancel, *model, *prompt, *msg, *what;
    const char *scope, *want = opt("MODEL", ""), *sum;
    jval *job = read_json(job_path);
    int memory, skills, explicit, stored = 0, ok;
    void *lock;
    buf in = {0}, report = {0};
    char first[11], last[11], today[11], *condensed;
    time_t now = time(NULL);
    reviewer w = {0};
    roots r;

    if (!job) return 1;
    w.run = run;
    w.sid = json_str(job, "session", "");
    w.project = json_str(job, "project", ".");
    w.key = "changes";
    scope = json_str(job, "scope", "");
    explicit = *json_str(job, "explicit", "") != 0;
    memory = strstr(scope, "memory") != NULL;
    skills = strstr(scope, "skills") != NULL;
    r = job_roots(job);
    lock_path = strf("%s/locks/%s.lock", r.data_dir, w.sid);
    w.cancel = cancel = strf("%s/locks/%s.cancel", r.data_dir, w.sid);
    if (!(lock = plat_lock_wait(lock_path, 0, 4000))) return 0; /* the hook has just tried this lock */
    remove(cancel);

    /* Same model: fork the session, so its cached prefix can be reused. Another model has no cache
     * to reuse, so it gets a condensed conversation instead. */
    model = transcript_model(json_str(job, "transcript", ""));
    condensed = strf("%s/state/%s.condensed", r.data_dir, w.sid);
    w.fork = (!*want || (model && strcmp(want, model) == 0)) && !plat_exists(condensed);
    w.model = *want ? want : model;
    w.effort = !*want || w.fork ? json_str(job, "effort", "") : "";
    w.turns = opt_int("MAX_TURNS", 16);
    w.timeout = opt_int("TIMEOUT", 300);
    if (w.fork) w.prior = transcript_prior_cost(json_str(job, "transcript", ""));
    transcript_days(json_str(job, "transcript", ""), first, last);
    strftime(today, sizeof today, "%Y-%m-%d", gmtime(&now));
    prompt = build_prompt(memory, skills, r.memory_dir, r.skills_dir, json_str(job, "focus", ""), first, last, today);
    if (w.fork) {
        ask_claude(&r, &w, prompt);
        /* A long conversation that is not in the cache can use up the budget before the first answer. The
         * condensed one is far smaller: use it now, and for the rest of this session. */
        if (strcmp(json_str(w.result, "subtype", ""), "error_max_budget_usd") == 0) {
            what = strf("%s fork", scope);
            log_run(&r, &w, what, w.model ? w.model : "default", "over the budget, trying again with a condensed conversation");
            free(what);
            write_file(condensed, "", 0);
            json_free(w.result);
            free(w.msg);
            w.result = NULL;
            w.msg = NULL;
            w.fork = 0;
        }
    }
    if (!w.fork) {
        char *digest = build_digest(json_str(job, "transcript", ""));
        buf_puts(&in, digest);
        free(digest);
        buf_puts(&in, prompt);
        ask_claude(&r, &w, in.p);
    }

    ok = w.answer != NULL;
    sum = json_str(w.answer, "summary", "");
    if (ok) stored = store_changes(&r, w.sid, w.answer, memory, skills, &report);
    if (!ok) msg = w.msg;
    else if (stored) msg = strf("%d change(s): %.300s", stored, sum);
    else msg = strf("nothing to save%s%.*s", *sum ? ": " : "", (int)utf8_cut(sum, 400), sum);
    if (!w.cancelled && !report.n && (!ok || explicit)) buf_printf(&report, "Background review: %s\n", msg);
    if (report.n) add_notice(&r, w.sid, report.p);
    what = strf("%s %s", scope, w.fork ? "fork" : "digest");
    log_run(&r, &w, what, w.model ? w.model : "default", msg);
    if (ok) plat_remove_tree(run); /* a failed run keeps its files for diagnosis */
    plat_unlock(lock);
    return ok ? 0 : 1;
}

/* ---- merging skills ---- */

/* Merges follow skill_mode like any other skill change; one that is written can be undone as a whole. */
#define MERGES_PER_RUN 40

static int store_merges(const roots *r, const reviewer *w, const jval *base, const jval *job, buf *report) {
    const jval *list = json_get(w->answer, "merges"), *m;
    const char *sum = json_str(w->answer, "summary", "");
    int done = 0, queued = 0, seen = 0, left = 0, direct = strcmp(mode_of("SKILL_MODE", "ask"), "auto") == 0;
    buf lines = {0};
    for (m = list && list->type == J_ARR ? list->child : NULL; m && seen < MERGES_PER_RUN; m = m->next, seen++) {
        char *mentions = merge_mentions(r, m, json_str(job, "config_dir", ""), w->project);
        char *text = merge_pack(r, m, base, mentions), *label, *why, *id = NULL, *undo = NULL, *late = NULL;
        jval *packed = json_parse(text, strlen(text));
        label = merge_label(packed);
        why = merge_apply(r, packed, 1, NULL);
        /* What cannot be written right now waits for the user instead of being lost. */
        if (!why && direct) late = merge_apply(r, packed, 0, &undo);
        if (!why && !undo && !(id = pending_store(r, text))) why = xstrdup("could not be queued");
        if (why) {
            char *msg = strf("refused %s: %s", label, why);
            log_line(r, w->sid, msg);
            buf_printf(&lines, "  refused: %s: %s\n", label, why);
            free(msg);
        } else if (undo) {
            done++;
            buf_printf(&lines, "  merged: %s (undo: /bgreview:rollback %s)\n%s", label, undo, mentions);
        } else {
            queued++;
            buf_printf(&lines, "  waiting for approval [%s]: %s%s%s\n", id, label, late ? ", could not be written now: " : "",
                       late ? late : "");
        }
        free(late);
        free(undo);
        json_free(packed);
        free(id);
        free(why);
        free(label);
        free(text);
        free(mentions);
    }
    for (; m; m = m->next) left++;
    if (left) {
        char *msg = strf("%d more proposed merge(s) not looked at, over the limit of %d per run: run /bgreview:tidy again", left,
                         MERGES_PER_RUN);
        log_line(r, w->sid, msg);
        buf_printf(&lines, "  %s\n", msg);
        free(msg);
    }
    buf_printf(report, "Skill merge: %.*s\n%s", (int)utf8_cut(sum, 400), *sum ? sum : seen ? "" : "nothing to merge",
               lines.p ? lines.p : "");
    if (queued) buf_puts(report, "Look: /bgreview:pending   Approve: /bgreview:apply <id>   Drop: /bgreview:reject <id>\n");
    buf_free(&lines);
    return done + queued;
}

static int cmd_tidy(const char *run) {
    char *job_path = strf("%s/job.json", run), *lock_path, *cancel, *base_text, *prompt, *msg, *model, *path, **names;
    const char *want = opt("MODEL", "");
    jval *job = read_json(job_path), *base, *last;
    buf report = {0};
    reviewer w = {0};
    size_t n;
    void *lock;
    roots r;
    int ok, explicit, stored = 0;
    double started = (double)time(NULL);

    if (!job) return 1;
    r = job_roots(job);
    explicit = *json_str(job, "explicit", "") != 0;
    w.run = run;
    w.sid = json_str(job, "session", "");
    w.project = json_str(job, "project", ".");
    w.key = "merges";
    lock_path = strf("%s/locks/tidy.lock", r.data_dir);
    w.cancel = cancel = strf("%s/locks/tidy.cancel", r.data_dir);
    if (!(lock = plat_lock_wait(lock_path, 0, 4000))) return 0;
    if (!explicit && !tidy_due(&r)) { /* another session's run came first */
        plat_remove_tree(run);
        plat_unlock(lock);
        return 0;
    }
    model = transcript_model(json_str(job, "transcript", ""));
    w.model = *want ? want : model;
    w.effort = json_str(job, "effort", "");
    w.turns = opt_int("TIDY_MAX_TURNS", 60);
    w.timeout = opt_int("TIDY_TIMEOUT", 900);

    names = library_candidates(&r, &n);
    path = strf("%s/tidy.json", r.data_dir);
    last = read_json(path);
    if (last) tidy_save(&r, json_num(last, "at", 0), started, json_get(last, "skills"), NULL, 0, NULL);
    else tidy_save(&r, started, started, NULL, names, n, NULL);
    base_text = merge_base(&r, names, n); /* before the reviewer reads anything, so later edits are noticed */
    base = json_parse(base_text, strlen(base_text));
    prompt = merge_prompt(&r, names, n, json_str(job, "focus", ""));
    ask_claude(&r, &w, prompt);
    ok = w.answer != NULL;
    if (ok) {
        stored = store_merges(&r, &w, base, job, &report);
        tidy_save(&r, (double)time(NULL), started, NULL, names, n, json_get(w.answer, "merges"));
        msg = strf("%d merge(s) written or proposed: %.300s", stored, json_str(w.answer, "summary", ""));
    } else {
        msg = w.msg;
        buf_printf(&report, "Skill merge: %s. Nothing was changed.\n", msg);
    }
    /* A run nobody asked for speaks up only when it matters, and in whichever session is used next. */
    if (explicit || !ok || stored) add_notice(&r, explicit ? w.sid : ANY_SESSION, report.p);
    log_run(&r, &w, explicit ? "tidy" : "auto tidy", w.model ? w.model : "default", msg);
    if (ok) plat_remove_tree(run);
    plat_unlock(lock);
    return ok ? 0 : 1;
}

static int usage(void) {
    fputs("usage: bgreview status | pending | show | skills\n"
          "Approve or drop changes inside Claude Code with /bgreview:apply and /bgreview:reject.\n"
          "The other modes (hook, worker, tidy, guard) are run by the plugin.\n", stderr);
    return 64;
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "";
    char *text;
    roots r;
    plat_init();
    if (strcmp(cmd, "hook") == 0 && argc == 3) return cmd_hook(argv[2]);
    if (strcmp(cmd, "worker") == 0 && argc == 3) return cmd_worker(argv[2]);
    if (strcmp(cmd, "tidy") == 0 && argc == 3) return cmd_tidy(argv[2]);
    if (strcmp(cmd, "guard") == 0) return cmd_guard();
    r = make_roots(NULL, NULL);
    if (!getenv("BGREVIEW_DATA_DIR") && !getenv("CLAUDE_PLUGIN_DATA")) find_data_dir(&r);
    if (strcmp(cmd, "status") == 0) text = status_text(&r);
    else if (strcmp(cmd, "pending") == 0) text = pending_list(&r, 0);
    else if (strcmp(cmd, "show") == 0) text = pending_list(&r, 1);
    else if (strcmp(cmd, "skills") == 0) text = library_text(&r);
    else return usage();
    fputs(text, stdout);
    return 0;
}
