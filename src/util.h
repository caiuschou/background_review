/* Buffers, strings, files and the small platform layer. All paths are UTF-8. */
#ifndef BGR_UTIL_H
#define BGR_UTIL_H

#include <stddef.h>

typedef struct { char *p; size_t n, cap; } buf;

void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t size);
char *xstrdup(const char *s);
char *strf(const char *fmt, ...);

void buf_add(buf *b, const char *s, size_t n);
void buf_puts(buf *b, const char *s);
void buf_printf(buf *b, const char *fmt, ...);
char *buf_take(buf *b);              /* never NULL; resets b */
void buf_free(buf *b);
size_t utf8_cut(const char *s, size_t max); /* longest prefix <= max on a character boundary */

char *read_file(const char *path, size_t *len);               /* NULL when unreadable */
char *read_from(const char *path, long long off, size_t *len); /* from off to EOF */
int write_file(const char *path, const char *data, size_t n);  /* temp file + rename */
int append_file(const char *path, const char *data);
char *hash_hex(const char *data, size_t n); /* FNV-1a 64: notices edits, not a security measure */

/* platform_win.c / platform_posix.c */
#define RUN_SPAWN_FAILED (-1)
#define RUN_TIMEOUT (-2)
#define RUN_CANCELLED (-3)

void plat_init(void);
int plat_mkdirs(const char *path);
int plat_exists(const char *path);
int plat_is_dir(const char *path);
int plat_replace(const char *from, const char *to);
int plat_remove(const char *path);
int plat_is_link(const char *path);
int plat_rmdir(const char *path);            /* only when empty */
void plat_copy_mode(const char *from, const char *to);
void plat_sleep_ms(int ms);
int plat_remove_tree(const char *path);      /* does not follow links */
char **plat_list(const char *dir, size_t *n); /* sorted names without . and .. */
char *plat_canonical(const char *path);       /* existing path, links resolved, '/' separators */
char *plat_self(void);
void plat_setenv(const char *k, const char *v); /* v == NULL unsets */
int plat_spawn_detached(char *const argv[]);
int plat_run(char *const argv[], const char *cwd, const char *in, const char *out, const char *err,
             int timeout_s, const char *cancel_file);
void *plat_lock(const char *path);            /* held until unlock/exit; NULL when taken */
void *plat_lock_wait(const char *path, int keep, int ms); /* keep: leave the file behind, for locks taken often */
void plat_unlock(void *h);
int plat_path_eq_n(const char *a, const char *b, size_t n); /* file-system case rules */
char *plat_find_exe(const char *name);
unsigned plat_pid(void);

#endif
