/* Merging narrow skills into broad ones: the reviewer proposes, this code checks and writes, after the
 * user's approval unless skill_mode is auto. One proposal:
 *   {"kind": "merge", "into": "x", "from": ["a", "b"], "changes": [...], "files": [...], "reason": "..."}
 * Queued proposals also hold "base", the tree hashes of the skills as the reviewer saw them. */
#ifndef BGR_MERGE_H
#define BGR_MERGE_H

#include "library.h"

int is_merge(const jval *m);
char *merge_label(const jval *m);
void merge_describe(buf *b, const jval *m, int full);

/* {"a": "<tree hash>", ...}; taken before the reviewer starts. */
char *merge_base(const roots *r, char **names, size_t n);
char *merge_prompt(const roots *r, char **names, size_t n, const char *focus);

/* The proposal as it is queued. mentions: files that still name the merged skills. */
char *merge_pack(const roots *r, const jval *m, const jval *base, const char *mentions);
char *merge_mentions(const roots *r, const jval *m, const char *config_dir, const char *project);

/* Returns NULL on success, else a malloc'd reason. Everything is written, or nothing. */
char *merge_apply(const roots *r, const jval *m, int check_only, char **id);

#endif
