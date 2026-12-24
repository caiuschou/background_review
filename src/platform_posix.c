#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <strings.h>
#endif

#include "util.h"

void plat_init(void) { umask(077); }

unsigned plat_pid(void) { return (unsigned)getpid(); }

int plat_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

int plat_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int plat_mkdirs(const char *path) {
    char *p = xstrdup(path), *s;
    for (s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0700);
            *s = '/';
        }
    mkdir(p, 0700);
    free(p);
    return plat_is_dir(path);
}

int plat_replace(const char *from, const char *to) { return rename(from, to) == 0; }

int plat_remove(const char *path) { return unlink(path) == 0; }

static int cmp_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **plat_list(const char *dir, size_t *n) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char **out = NULL;
    *n = 0;
    if (!d) return NULL;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        out = xrealloc(out, (*n + 1) * sizeof *out);
        out[(*n)++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (*n) qsort(out, *n, sizeof *out, cmp_names);
    return out;
}

int plat_is_link(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

int plat_rmdir(const char *path) { return rmdir(path) == 0; }

void plat_copy_mode(const char *from, const char *to) {
    struct stat st;
    if (stat(from, &st) == 0) chmod(to, st.st_mode & 0777);
}

void plat_sleep_ms(int ms) {
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}

int plat_remove_tree(const char *path) {
    struct stat st;
    size_t i, n;
    char **names;
    if (lstat(path, &st) != 0) return 1;
    if (!S_ISDIR(st.st_mode)) return unlink(path) == 0;
    names = plat_list(path, &n);
    for (i = 0; i < n; i++) {
        char *c = strf("%s/%s", path, names[i]);
        plat_remove_tree(c);
        free(c);
        free(names[i]);
    }
    free(names);
    return rmdir(path) == 0;
}

char *plat_canonical(const char *path) { return realpath(path, NULL); }

char *plat_self(void) {
#ifdef __APPLE__
    char tmp[PATH_MAX];
    uint32_t n = sizeof tmp;
    return _NSGetExecutablePath(tmp, &n) == 0 ? realpath(tmp, NULL) : NULL;
#else
    return realpath("/proc/self/exe", NULL);
#endif
}

void plat_setenv(const char *k, const char *v) {
    if (v) setenv(k, v, 1);
    else unsetenv(k);
}

int plat_path_eq_n(const char *a, const char *b, size_t n) {
#ifdef __APPLE__
    return strncasecmp(a, b, n) == 0;
#else
    return strncmp(a, b, n) == 0;
#endif
}

char *plat_find_exe(const char *name) {
    const char *p = getenv("PATH");
    while (p && *p) {
        size_t n = strcspn(p, ":");
        char *c = strf("%.*s/%s", (int)n, p, name);
        if (access(c, X_OK) == 0 && !plat_is_dir(c)) return c;
        free(c);
        p += n;
        if (*p) p++;
    }
    return NULL;
}

int plat_spawn_detached(char *const argv[]) {
    pid_t pid = fork();
    int st;
    if (pid < 0) return 0;
    if (pid == 0) {
        int fd;
        setsid();
        pid = fork();
        if (pid != 0) _exit(pid < 0);
        fd = open("/dev/null", O_RDWR);
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        for (fd = 3; fd < 256; fd++) close(fd);
        execv(argv[0], argv);
        _exit(127);
    }
    return waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int plat_run(char *const argv[], const char *cwd, const char *in, const char *out, const char *err,
             int timeout_s, const char *cancel_file) {
    time_t start = time(NULL);
    pid_t pid = fork();
    int st, rc;
    if (pid < 0) return RUN_SPAWN_FAILED;
    if (pid == 0) {
        int i = open(in, O_RDONLY), o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        setpgid(0, 0);
        if (i < 0 || o < 0 || e < 0 || chdir(cwd) != 0) _exit(127);
        dup2(i, 0);
        dup2(o, 1);
        dup2(e, 2);
        for (i = 3; i < 256; i++) close(i); /* do not pass the session lock on */
        execv(argv[0], argv);
        _exit(127);
    }
    setpgid(pid, pid);
    for (;;) {
        struct timespec ts = {0, 250000000};
        if (waitpid(pid, &st, WNOHANG) == pid)
            return WIFEXITED(st) ? (WEXITSTATUS(st) == 127 ? RUN_SPAWN_FAILED : WEXITSTATUS(st)) : 1;
        if (time(NULL) - start > timeout_s) rc = RUN_TIMEOUT;
        else if (plat_exists(cancel_file)) rc = RUN_CANCELLED;
        else {
            nanosleep(&ts, NULL);
            continue;
        }
        kill(-pid, SIGKILL);
        waitpid(pid, &st, 0);
        return rc;
    }
}

typedef struct { int fd; char *path; } file_lock; /* path: remove it on unlock; NULL for a kept file */

void *plat_lock_wait(const char *path, int keep, int ms) {
    for (;; ms -= 50) {
        struct stat held, now;
        int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0) {
            /* The previous holder may have removed the file between our open and flock: then the lock is worthless. */
            if (flock(fd, LOCK_EX | LOCK_NB) == 0 && fstat(fd, &held) == 0 && stat(path, &now) == 0 &&
                held.st_ino == now.st_ino && held.st_dev == now.st_dev) {
                file_lock *l = xcalloc(1, sizeof *l);
                l->fd = fd;
                l->path = keep ? NULL : xstrdup(path);
                return l;
            }
            close(fd);
        }
        if (ms <= 0) return NULL;
        plat_sleep_ms(50);
    }
}

void *plat_lock(const char *path) { return plat_lock_wait(path, 0, 0); }

void plat_unlock(void *h) {
    file_lock *l = h;
    if (l->path) unlink(l->path); /* while still locked, so it cannot be another holder's file */
    close(l->fd);
    free(l->path);
    free(l);
}
