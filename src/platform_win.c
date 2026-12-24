/* Windows layer. bgreview.manifest sets the process code page to UTF-8, so the
 * A-suffixed APIs, fopen, getenv and argv all carry UTF-8. */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define PATH_CAP 4096

void plat_init(void) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
}

unsigned plat_pid(void) { return (unsigned)GetCurrentProcessId(); }

int plat_exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

int plat_is_dir(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

int plat_mkdirs(const char *path) {
    char *p = xstrdup(path), *s;
    for (s = p + 1; *s; s++)
        if ((*s == '/' || *s == '\\') && s[-1] != ':') {
            char c = *s;
            *s = 0;
            CreateDirectoryA(p, NULL);
            *s = c;
        }
    CreateDirectoryA(p, NULL);
    free(p);
    return plat_is_dir(path);
}

/* After a failed call on path: waits a little and returns 1 when another program, such as a virus
 * scanner, may only be holding the file for a moment. Gives up after two seconds. */
static int wait_if_busy(const char *path, int *tries) {
    DWORD err = GetLastError(), a = GetFileAttributesA(path);
    if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) return 0;
    if (a != INVALID_FILE_ATTRIBUTES && (a & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY))) return 0;
    if (++*tries > 40) return 0;
    Sleep(50);
    return 1;
}

int plat_replace(const char *from, const char *to) {
    int tries = 0;
    do {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return 1;
    } while (wait_if_busy(to, &tries));
    return 0;
}

int plat_remove(const char *path) {
    int tries = 0;
    do {
        if (DeleteFileA(path)) return 1;
    } while (wait_if_busy(path, &tries));
    return 0;
}

static int cmp_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **plat_list(const char *dir, size_t *n) {
    char *pat = strf("%s/*", dir), **out = NULL;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    *n = 0;
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        out = xrealloc(out, (*n + 1) * sizeof *out);
        out[(*n)++] = xstrdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (*n) qsort(out, *n, sizeof *out, cmp_names);
    return out;
}

int plat_is_link(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

int plat_rmdir(const char *path) { return RemoveDirectoryA(path) != 0; }

void plat_copy_mode(const char *from, const char *to) {
    (void)from;
    (void)to;
}

void plat_sleep_ms(int ms) { Sleep((DWORD)ms); }

int plat_remove_tree(const char *path) {
    DWORD a = GetFileAttributesA(path);
    size_t i, n;
    char **names;
    if (a == INVALID_FILE_ATTRIBUTES) return 1;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileA(path) != 0;
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        names = plat_list(path, &n);
        for (i = 0; i < n; i++) {
            char *c = strf("%s/%s", path, names[i]);
            plat_remove_tree(c);
            free(c);
            free(names[i]);
        }
        free(names);
    }
    return RemoveDirectoryA(path) != 0;
}

char *plat_canonical(const char *path) {
    char tmp[PATH_CAP], *s, *r;
    DWORD n;
    HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    n = GetFinalPathNameByHandleA(h, tmp, sizeof tmp, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= sizeof tmp) return NULL;
    s = tmp;
    if (strncmp(s, "\\\\?\\UNC\\", 8) == 0) {
        s += 6;
        s[0] = '\\';
    } else if (strncmp(s, "\\\\?\\", 4) == 0) {
        s += 4;
    }
    r = xstrdup(s);
    for (s = r; *s; s++)
        if (*s == '\\') *s = '/';
    return r;
}

char *plat_self(void) {
    char tmp[PATH_CAP], *s;
    DWORD n = GetModuleFileNameA(NULL, tmp, sizeof tmp);
    if (n == 0 || n >= sizeof tmp) return NULL;
    for (s = tmp; *s; s++)
        if (*s == '\\') *s = '/';
    return xstrdup(tmp);
}

void plat_setenv(const char *k, const char *v) {
    _putenv_s(k, v ? v : "");
    SetEnvironmentVariableA(k, v);
}

int plat_path_eq_n(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n) == 0; }

char *plat_find_exe(const char *name) {
    static const char *const ext[] = {".exe", ".cmd"};
    char tmp[PATH_CAP];
    size_t i;
    for (i = 0; i < 2; i++) {
        DWORD n = SearchPathA(NULL, name, ext[i], sizeof tmp, tmp, NULL);
        if (n > 0 && n < sizeof tmp) return xstrdup(tmp);
    }
    return NULL;
}

/* CommandLineToArgvW quoting rules. */
static void quote_arg(buf *b, const char *a) {
    size_t slashes = 0;
    if (b->n) buf_puts(b, " ");
    buf_puts(b, "\"");
    for (; *a; a++) {
        if (*a == '\\') {
            slashes++;
            continue;
        }
        if (*a == '"') slashes = slashes * 2 + 1;
        while (slashes) {
            buf_puts(b, "\\");
            slashes--;
        }
        buf_add(b, a, 1);
    }
    slashes *= 2;
    while (slashes--) buf_puts(b, "\\");
    buf_puts(b, "\"");
}

static char *command_line(char *const argv[]) {
    buf b = {0};
    size_t i, n = strlen(argv[0]);
    int batch = n > 4 && _stricmp(argv[0] + n - 4, ".cmd") == 0;
    if (batch) buf_puts(&b, "cmd.exe /d /s /c \"");
    for (i = 0; argv[i]; i++) quote_arg(&b, argv[i]);
    if (batch) buf_puts(&b, "\"");
    return buf_take(&b);
}

int plat_spawn_detached(char *const argv[]) {
    /* No handle inheritance: a child holding the hook's stdout would keep Claude waiting. */
    DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi = {0};
    int tries, ok = 0;
    for (tries = 0; tries < 2 && !ok; tries++) {
        char *cmd = command_line(argv);
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi);
        free(cmd);
        flags &= ~(DWORD)CREATE_BREAKAWAY_FROM_JOB; /* the enclosing job may forbid it */
    }
    if (!ok) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

static HANDLE open_inherit(const char *path, int write) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    return CreateFileA(path, write ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       write ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

int plat_run(char *const argv[], const char *cwd, const char *in, const char *out, const char *err,
             int timeout_s, const char *cancel_file) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE job = CreateJobObjectA(NULL, NULL);
    ULONGLONG start = GetTickCount64();
    char *cmd = command_line(argv);
    int ok, rc;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = open_inherit(in, 0);
    si.hStdOutput = open_inherit(out, 1);
    si.hStdError = open_inherit(err, 1);
    ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, cwd, &si, &pi);
    free(cmd);
    CloseHandle(si.hStdInput);
    CloseHandle(si.hStdOutput);
    CloseHandle(si.hStdError);
    if (!ok) {
        if (job) CloseHandle(job);
        return RUN_SPAWN_FAILED;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    for (;;) {
        DWORD code = 1;
        if (WaitForSingleObject(pi.hProcess, 250) == WAIT_OBJECT_0) {
            GetExitCodeProcess(pi.hProcess, &code);
            rc = (int)(code & 0x7FFFFFFF);
            break;
        }
        if (GetTickCount64() - start > (ULONGLONG)timeout_s * 1000) {
            rc = RUN_TIMEOUT;
        } else if (plat_exists(cancel_file)) {
            rc = RUN_CANCELLED;
        } else {
            continue;
        }
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        break;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    return rc;
}

/* A deleted file keeps its name until every program has closed it, and nobody can open it meanwhile.
 * Under ~/.claude/plugins that has been seen to take two seconds. */
void *plat_lock_wait(const char *path, int keep, int ms) {
    for (;; ms -= 50) {
        /* A kept file is shared and locked by range, so that a program merely looking at it is no obstacle. */
        HANDLE h = CreateFileA(path, GENERIC_WRITE, keep ? FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE : 0, NULL,
                               OPEN_ALWAYS, keep ? FILE_ATTRIBUTE_NORMAL : FILE_FLAG_DELETE_ON_CLOSE, NULL);
        OVERLAPPED at = {0};
        if (h != INVALID_HANDLE_VALUE) {
            if (!keep || LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) return h;
            CloseHandle(h);
        }
        if (ms <= 0) return NULL;
        Sleep(50);
    }
}

void *plat_lock(const char *path) { return plat_lock_wait(path, 0, 0); }

void plat_unlock(void *h) { CloseHandle(h); }
