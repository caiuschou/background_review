/* The skill library: which skills bgreview may merge, and an undoable record of every skill write.
 *
 *   <data>/ledger.jsonl         one line per change, adoption or pin
 *   <data>/archive/<id>/<path>  what each changed or removed file held before change <id>
 *   <data>/journal.json         the change being written; emptied when it is done */
#ifndef BGR_LIBRARY_H
#define BGR_LIBRARY_H

#include "changes.h"

typedef struct {
    char *path;   /* relative to skills_dir */
    char *data;   /* new content; NULL removes the file */
    size_t n;
    char *expect; /* hash the file must have now, "" when it must not exist */
    char *like;   /* file to copy permissions from, or NULL to keep the current ones */
} edit;

typedef struct {
    char *rel; /* relative to the skill */
    char *data;
    size_t n;
} skill_file;

typedef struct {
    skill_file *v;
    size_t n;
    char *hash; /* over all names and contents */
} skill_tree;

void edits_free(edit *e, size_t n);

/* Writes all edits or none. Returns NULL and the change's id on success, else a malloc'd reason. */
char *library_commit(const roots *r, const char *op, const char *note, const edit *e, size_t n, char **id);
/* Undoes a change that was cut off by a crash. Cheap when there is none. */
void library_recover(const roots *r);

/* Every file of a skill. Returns NULL on success, else a malloc'd reason. */
char *tree_load(const roots *r, const char *skill, skill_tree *t);
const skill_file *tree_find(const skill_tree *t, const char *rel);
void tree_free(skill_tree *t);

#define SKILL_MANAGED 1 /* created by bgreview, or adopted by the user */
#define SKILL_PINNED 2
int library_state(const roots *r, const char *skill);
/* NULL when the skill may take part in a merge, else a malloc'd reason. */
char *library_unmergeable(const roots *r, const char *skill);
/* Names of the skills that may be merged. */
char **library_candidates(const roots *r, size_t *n);

/* Answers to the user's commands. op: adopt, pin or unpin. */
char *library_text(const roots *r);
char *library_mark(const roots *r, const char *op, const char *skill);
char *library_rollback(const roots *r, const char *id);

#endif
