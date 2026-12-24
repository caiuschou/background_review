/* Reading the session transcript and talking to the reviewer model. */
#ifndef BGR_REVIEW_H
#define BGR_REVIEW_H

#include "json.h"

typedef struct {
    int turns;         /* user turns since the last memory review */
    int iters;         /* tool-calling model responses since the last skill review */
    long long offset;  /* transcript bytes already counted */
    char last_id[80];  /* last assistant message counted: one response spans several records */
    int refine;        /* /bgreview:refine typed this turn */
    char *focus;
} counters;

/* Counts new transcript records. A direct write to memory or a skill resets that counter. */
void scan_transcript(const char *path, const char *memory_dir, counters *c);

/* Last model that answered in the main conversation, or NULL. */
char *transcript_model(const char *path);
/* What the session had cost when it was last resumed. A fork starts counting there, not at zero. */
double transcript_prior_cost(const char *path);

/* Condensed conversation for a reviewer on another model. */
char *build_digest(const char *path);

/* Days (YYYY-MM-DD, UTC) of the first and last dated record; both empty when there is none. */
void transcript_days(const char *path, char first[11], char last[11]);

/* first, last, today: the conversation's days and the current one, YYYY-MM-DD; first may be empty. */
char *build_prompt(int memory, int skills, const char *memory_dir, const char *skills_dir, const char *focus,
                   const char *first, const char *last, const char *today);

/* The outermost JSON object with this member in the reviewer's answer, or NULL. */
jval *extract_json(const char *text, const char *key);

#endif
