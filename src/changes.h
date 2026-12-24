/* Proposals from the review: validation, applying, and the approval queue. */
#ifndef BGR_CHANGES_H
#define BGR_CHANGES_H

#include "json.h"

typedef struct {
    char *memory_dir, *skills_dir, *data_dir;
} roots;

/* Applies one change. Returns NULL on success, else a malloc'd reason.
 * check_only validates against the current files without writing.
 * id, when not NULL, receives the id that undoes a skill change. */
char *change_apply(const roots *r, const jval *change, int check_only, char **id);
/* The text a file has after the change; cur is NULL for a new file. may_rewrite allows op "write". */
char *change_render(const jval *change, const char *cur, size_t len, int may_rewrite, char **text);

const char *skill_path_problem(const char *path, int assets); /* NULL when fine */
int auto_exec_count(const char *text);
int inside_root(const char *root, const char *path);

/* "skill deploy/SKILL.md (replace)", "merge a, b -> c" */
char *change_label(const jval *change);

char *pending_add(const roots *r, const jval *change); /* id, or NULL on I/O error */
char *pending_store(const roots *r, const char *json);
size_t pending_count(const roots *r);
size_t pending_merges(const roots *r);
char *pending_list(const roots *r, int full);
/* ids: whitespace-separated ids or "all". Returns a report for the user. */
char *pending_decide(const roots *r, const char *ids, int approve);

#endif
