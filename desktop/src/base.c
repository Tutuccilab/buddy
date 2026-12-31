#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <shellapi.h>
#include <direct.h>
#else
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#endif
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "base.h"

/* ================================================================================================= threads */
#ifdef _WIN32
struct Mutex { SRWLOCK l; };
Mutex *mutex_new(void) { return calloc(1, sizeof(Mutex)); }
void mutex_lock(Mutex *m) { AcquireSRWLockExclusive(&m->l); }
void mutex_unlock(Mutex *m) { ReleaseSRWLockExclusive(&m->l); }
static CONDITION_VARIABLE pool_wake, pool_done;
static void cond_wait(CONDITION_VARIABLE *c, Mutex *m) { SleepConditionVariableSRW(c, &m->l, INFINITE, 0); }
#define cond_all WakeAllConditionVariable
#else
struct Mutex { pthread_mutex_t l; };
Mutex *mutex_new(void) { Mutex *m = calloc(1, sizeof *m); pthread_mutex_init(&m->l, NULL); return m; }
void mutex_lock(Mutex *m) { pthread_mutex_lock(&m->l); }
void mutex_unlock(Mutex *m) { pthread_mutex_unlock(&m->l); }
static pthread_cond_t pool_wake = PTHREAD_COND_INITIALIZER, pool_done = PTHREAD_COND_INITIALIZER;
static void cond_wait(pthread_cond_t *c, Mutex *m) { pthread_cond_wait(c, &m->l); }
#define cond_all pthread_cond_broadcast
#endif

typedef struct { void (*fn)(void *); void *arg; } Start;
#ifdef _WIN32
static DWORD WINAPI thread_main(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return 0; }
#else
static void *thread_main(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return NULL; }
#endif
void thread_start(void (*fn)(void *), void *arg) {
    Start *s = malloc(sizeof *s);
    s->fn = fn; s->arg = arg;
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 8 << 20, thread_main, s, 0, NULL);
    if (h) CloseHandle(h);
#else
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &a, thread_main, s);
#endif
}

int cpu_count(void) {
    static int n;
    if (n) return n;
    const char *e = getenv("BUDDY_THREADS");
    int k = e ? atoi(e) : 0;
    if (k < 1) {
#ifdef _WIN32
        SYSTEM_INFO s; GetSystemInfo(&s); k = (int)s.dwNumberOfProcessors;
#else
        k = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
    }
    return n = CLAMP(k, 1, 64);
}

double now(void) {
#ifdef _WIN32
    LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + 1e-9 * t.tv_nsec;
#endif
}
void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}
void time_stamp(char out[32], const char *fmt) {
    time_t t = time(NULL);
    strftime(out, 32, fmt, localtime(&t));
}

/* ================================================================================================= errors, memory */
struct MemHead { MemHead *prev, *next; Guard *owner; void *base; size_t bytes; };
static TLS Guard *guard_top;
static Mutex mem_lock =
#ifdef _WIN32
    { SRWLOCK_INIT };
#else
    { PTHREAD_MUTEX_INITIALIZER };
#endif
volatile int cancel_requested;

void guard_enter(Guard *g) {
    g->up = guard_top; g->first = NULL; g->message[0] = 0;
    guard_top = g;
}
void guard_ok(Guard *g) {                   /* the memory now belongs to the block around this one (or to nobody) */
    mutex_lock(&mem_lock);
    MemHead *h = g->first;
    while (h) {
        MemHead *n = h->next;
        h->owner = g->up; h->prev = NULL; h->next = NULL;
        if (g->up) {
            h->next = g->up->first;
            if (h->next) h->next->prev = h;
            g->up->first = h;
        }
        h = n;
    }
    g->first = NULL;
    mutex_unlock(&mem_lock);
    guard_top = g->up;
}
_Noreturn void fail(const char *fmt, ...) {
    char text[2048];
    va_list a; va_start(a, fmt); vsnprintf(text, sizeof text, fmt, a); va_end(a);
    Guard *g = guard_top;
    if (!g) { fprintf(stderr, "error: %s\n", text); exit(1); }
    memcpy(g->message, text, sizeof text);
    mutex_lock(&mem_lock);
    MemHead *h = g->first;
    g->first = NULL;
    while (h) { MemHead *n = h->next; free(h->base); h = n; }
    mutex_unlock(&mem_lock);
    guard_top = g->up;
    longjmp(g->env, 1);
}
void check_cancel(void) { if (cancel_requested) fail("stopped"); }

static void *mem_get(size_t bytes, bool zero) {
    size_t total = bytes + sizeof(MemHead) + 64 + 64;       /* 64 spare bytes at the end: vector loads may read past it */
    char *b = zero ? calloc(1, total) : malloc(total);
    if (!b) fail("not enough memory (%.0f MB more needed)", bytes / 1e6);
    char *p = (char *)(((uintptr_t)b + sizeof(MemHead) + 63) & ~(uintptr_t)63);
    MemHead *h = (MemHead *)p - 1;
    h->base = b; h->bytes = bytes; h->prev = NULL; h->next = NULL; h->owner = guard_top;
    if (guard_top) {
        mutex_lock(&mem_lock);
        h->next = guard_top->first;
        if (h->next) h->next->prev = h;
        guard_top->first = h;
        mutex_unlock(&mem_lock);
    }
    return p;
}
void *mem(size_t bytes) { return mem_get(bytes, true); }
void *mem_raw(size_t bytes) { return mem_get(bytes, false); }
void mem_free(void *p) {
    if (!p) return;
    MemHead *h = (MemHead *)p - 1;
    if (h->owner) {
        mutex_lock(&mem_lock);
        if (h->owner) {
            if (h->prev) h->prev->next = h->next; else h->owner->first = h->next;
            if (h->next) h->next->prev = h->prev;
        }
        mutex_unlock(&mem_lock);
    }
    free(h->base);
}
void mem_disown(void *p) {                   /* no block frees it after an error any more: mem_free() it yourself */
    if (!p) return;
    MemHead *h = (MemHead *)p - 1;
    mutex_lock(&mem_lock);
    if (h->owner) {
        if (h->prev) h->prev->next = h->next; else h->owner->first = h->next;
        if (h->next) h->next->prev = h->prev;
        h->owner = NULL; h->prev = NULL; h->next = NULL;
    }
    mutex_unlock(&mem_lock);
}
void *mem_grow(void *p, size_t old_bytes, size_t new_bytes) {
    void *q = mem_raw(new_bytes);
    if (p) { memcpy(q, p, MIN(old_bytes, new_bytes)); mem_free(p); }
    if (new_bytes > old_bytes) memset((char *)q + old_bytes, 0, new_bytes - old_bytes);
    return q;
}

/* ================================================================================================= parallel_for */
static struct {
    Mutex *lock;
    int threads, n, next, busy, epoch;
    void (*fn)(void *, int);
    void *ctx;
    Guard *owner;
    char error[2048];
    volatile int failed;
} pool;
static TLS bool in_pool;

static void pool_work(void) {
    Guard g;
    if (TRY(&g)) {
        for (;;) {
            int i = __atomic_fetch_add(&pool.next, 1, __ATOMIC_RELAXED);
            if (i >= pool.n || pool.failed) break;
            pool.fn(pool.ctx, i);
        }
        g.up = pool.owner;                                   /* what the workers allocated belongs to the caller */
        guard_ok(&g);
        guard_top = NULL;
    } else {
        mutex_lock(pool.lock);
        if (!pool.failed) { memcpy(pool.error, g.message, sizeof pool.error); pool.failed = 1; }
        mutex_unlock(pool.lock);
    }
}
static void pool_thread(void *arg) {
    (void)arg;
    in_pool = true;
    int seen = 0;
    for (;;) {
        mutex_lock(pool.lock);
        while (pool.epoch == seen) cond_wait(&pool_wake, pool.lock);
        seen = pool.epoch;
        mutex_unlock(pool.lock);
        pool_work();
        guard_top = NULL;
        mutex_lock(pool.lock);
        if (--pool.busy == 0) cond_all(&pool_done);
        mutex_unlock(pool.lock);
    }
}
static Mutex pool_user =
#ifdef _WIN32
    { SRWLOCK_INIT };
#else
    { PTHREAD_MUTEX_INITIALIZER };
#endif

static bool pool_take(bool wait) {
    if (wait) { mutex_lock(&pool_user); return true; }
#ifdef _WIN32
    return TryAcquireSRWLockExclusive(&pool_user.l);
#else
    return !pthread_mutex_trylock(&pool_user.l);
#endif
}
static void parallel(int n, void (*fn)(void *ctx, int i), void *ctx, bool wait) {
    if (n <= 0) return;
    if (n == 1 || in_pool || cpu_count() == 1 || !pool_take(wait)) { for (int i = 0; i < n; i++) fn(ctx, i); return; }
    if (!pool.lock) {
        pool.lock = mutex_new();
        pool.threads = cpu_count() - 1;
        for (int i = 0; i < pool.threads; i++) thread_start(pool_thread, NULL);
    }
    Guard *mine = guard_top;
    mutex_lock(pool.lock);
    pool.fn = fn; pool.ctx = ctx; pool.n = n; pool.next = 0; pool.failed = 0; pool.owner = mine;
    pool.busy = pool.threads; pool.epoch++;
    cond_all(&pool_wake);
    mutex_unlock(pool.lock);
    in_pool = true;
    pool_work();
    in_pool = false;
    mutex_lock(pool.lock);
    while (pool.busy) cond_wait(&pool_done, pool.lock);
    mutex_unlock(pool.lock);
    guard_top = mine;
    bool bad = pool.failed;
    char text[2048];
    if (bad) memcpy(text, pool.error, sizeof text);
    mutex_unlock(&pool_user);
    if (bad) fail("%s", text);
}
void parallel_for(int n, void (*fn)(void *ctx, int i), void *ctx) { parallel(n, fn, ctx, true); }
void parallel_draw(int n, void (*fn)(void *ctx, int i), void *ctx) { parallel(n, fn, ctx, false); }

/* ================================================================================================= strings */
char *str_dupn(const char *s, size_t n) { char *p = mem_raw(n + 1); memcpy(p, s, n); p[n] = 0; return p; }
char *str_dup(const char *s) { return s ? str_dupn(s, strlen(s)) : NULL; }
char *str_fmt(const char *fmt, ...) {
    va_list a, b; va_start(a, fmt); va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a); va_end(a);
    char *p = mem_raw((size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, b); va_end(b);
    return p;
}
bool str_eq(const char *a, const char *b) { return a && b && !strcmp(a, b); }
bool str_eqi(const char *a, const char *b) {
    if (!a || !b) return false;
    for (; *a && *b; a++, b++) if (tolower((u8)*a) != tolower((u8)*b)) return false;
    return *a == *b;
}
bool str_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
bool str_ends(const char *s, const char *e) { size_t n = strlen(s), m = strlen(e); return n >= m && !strcmp(s + n - m, e); }
bool str_endsi(const char *s, const char *e) { size_t n = strlen(s), m = strlen(e); return n >= m && str_eqi(s + n - m, e); }
char *str_trim(const char *s) {
    while (isspace((u8)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((u8)s[n - 1])) n--;
    return str_dupn(s, n);
}
void buf_add(Buf *b, const void *data, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = MAX(b->cap * 2, b->n + n + 64);
        char *q = mem_raw(c);
        if (b->v) { memcpy(q, b->v, b->n); mem_free(b->v); }
        b->v = q; b->cap = c;
    }
    memcpy(b->v + b->n, data, n);
    b->n += n; b->v[b->n] = 0;
}
void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_fmt(Buf *b, const char *fmt, ...) {
    char small[512];
    va_list a, c; va_start(a, fmt); va_copy(c, a);
    int n = vsnprintf(small, sizeof small, fmt, a); va_end(a);
    if (n < (int)sizeof small) buf_add(b, small, (size_t)n);
    else { char *p = malloc((size_t)n + 1); vsnprintf(p, (size_t)n + 1, fmt, c); buf_add(b, p, (size_t)n); free(p); }
    va_end(c);
}
char *py_repr(double v, char out[40]) {
    if (isnan(v)) return strcpy(out, "nan");
    if (isinf(v)) return strcpy(out, v < 0 ? "-inf" : "inf");
    if (v == 0) return strcpy(out, signbit(v) ? "-0.0" : "0.0");
    char e[32];
    int digits = 1;
    for (; digits <= 17; digits++) { snprintf(e, sizeof e, "%.*e", digits - 1, v); if (strtod(e, NULL) == v) break; }
    if (digits > 17) { digits = 17; snprintf(e, sizeof e, "%.16e", v); }
    int ex = atoi(strchr(e, 'e') + 1);
    if (ex < -4 || ex >= 16) {                                /* 1e-07, 1.5e+16 */
        char *p = strchr(e, 'e'); *p = 0;
        snprintf(out, 40, "%.24se%c%02d", e, ex < 0 ? '-' : '+', abs(ex) % 1000);
    } else {
        snprintf(out, 40, "%.*f", MAX(digits - 1 - ex, 0), v);
        if (!strchr(out, '.')) strcat(out, ".0");
    }
    return out;
}

/* ================================================================================================= files */
#ifdef _WIN32
static wchar_t *wide(const char *s) {                       /* absolute paths get \\?\, so long names work */
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)(n + 1));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    for (wchar_t *p = w; *p; p++) if (*p == L'/') *p = L'\\';
    if (n < 200 || !wcsncmp(w, L"\\\\?\\", 4)) return w;
    wchar_t full[4096];
    DWORD k = GetFullPathNameW(w, 4096, full, NULL);
    if (!k || k >= 4096) return w;
    free(w);
    wchar_t *r = malloc(sizeof(wchar_t) * (k + 16));
    if (full[0] == L'\\' && full[1] == L'\\') { wcscpy(r, L"\\\\?\\UNC\\"); wcscat(r, full + 2); }
    else { wcscpy(r, L"\\\\?\\"); wcscat(r, full); }
    return r;
}
static char *narrow(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = mem_raw((size_t)n + 1);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    for (char *p = s; *p; p++) if (*p == '\\') *p = '/';
    return s;
}
static DWORD attributes(const char *p) { wchar_t *w = wide(p); DWORD a = GetFileAttributesW(w); free(w); return a; }
bool file_exists(const char *p) { DWORD a = p ? attributes(p) : INVALID_FILE_ATTRIBUTES; return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
i64 file_time(const char *p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = wide(p);
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    return ok ? (i64)(((u64)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime) : 0;
}
bool dir_exists(const char *p) { DWORD a = p ? attributes(p) : INVALID_FILE_ATTRIBUTES; return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static bool make_dir(const char *p) { wchar_t *w = wide(p); bool ok = CreateDirectoryW(w, NULL); free(w); return ok; }
bool file_delete(const char *p) { wchar_t *w = wide(p); bool ok = DeleteFileW(w); free(w); return ok; }
bool file_rename(const char *a, const char *b) {
    wchar_t *x = wide(a), *y = wide(b);
    bool ok = MoveFileExW(x, y, MOVEFILE_REPLACE_EXISTING);
    free(x); free(y);
    return ok;
}
StrList dir_list(const char *path) {
    StrList l = {0};
    char *pat = path_join(path, "*");
    wchar_t *w = wide(pat);
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW(w, &d);
    free(w); mem_free(pat);
    if (h == INVALID_HANDLE_VALUE) return l;
    do if (wcscmp(d.cFileName, L".") && wcscmp(d.cFileName, L"..")) PUSH(l, narrow(d.cFileName)); while (FindNextFileW(h, &d));
    FindClose(h);
    for (int i = 1; i < l.n; i++) for (int j = i; j && strcmp(l.v[j - 1], l.v[j]) > 0; j--) { char *t = l.v[j]; l.v[j] = l.v[j - 1]; l.v[j - 1] = t; }
    return l;
}
bool path_is_abs(const char *p) { return (isalpha((u8)p[0]) && p[1] == ':') || p[0] == '/' || p[0] == '\\'; }
char *path_full(const char *p) {
    int n = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)n), full[4096];
    MultiByteToWideChar(CP_UTF8, 0, p, -1, w, n);
    DWORD k = GetFullPathNameW(w, 4096, full, NULL);
    free(w);
    return k && k < 4096 ? narrow(full) : str_dup(p);
}
char *exe_dir(void) { wchar_t w[4096]; GetModuleFileNameW(NULL, w, 4096); return path_dir(narrow(w)); }
char *home_dir(void) { wchar_t w[4096]; DWORD n = GetEnvironmentVariableW(L"USERPROFILE", w, 4096); return n && n < 4096 ? narrow(w) : str_dup("."); }

struct File { HANDLE h; };
File *f_open(const char *path, const char *mode) {
    wchar_t *w = wide(path);
    bool add = mode[0] == 'a', wr = mode[0] == 'w' || add;
    HANDLE h = CreateFileW(w, wr ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, NULL, add ? OPEN_ALWAYS : wr ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD err = GetLastError();
    if (add && h != INVALID_HANDLE_VALUE) { LARGE_INTEGER zero = {0}; SetFilePointerEx(h, zero, NULL, FILE_END); }
    free(w);
    if (h == INVALID_HANDLE_VALUE) fail("cannot open %s%s%s", path, wr ? " for writing" : "",
                                        err == ERROR_SHARING_VIOLATION ? " (it is open in another program)" : "");
    File *f = malloc(sizeof *f); f->h = h; return f;
}
void f_read(File *f, i64 off, void *dst, size_t n) {
    while (n) {
        OVERLAPPED o = {0}; o.Offset = (DWORD)off; o.OffsetHigh = (DWORD)(off >> 32);
        DWORD want = (DWORD)MIN(n, (size_t)64 << 20), got = 0;
        if (!ReadFile(f->h, dst, want, &got, &o) || !got) fail("unexpected end of file (or a read error)");
        dst = (char *)dst + got; off += got; n -= got;
    }
}
void f_write(File *f, const void *src, size_t n) {
    while (n) {
        DWORD put = 0, want = (DWORD)MIN(n, (size_t)64 << 20);
        if (!WriteFile(f->h, src, want, &put, NULL) || !put) { CloseHandle(f->h); free(f); fail("cannot write to the disk (is it full?)"); }
        src = (const char *)src + put; n -= put;
    }
}
i64 f_size(File *f) { LARGE_INTEGER s; GetFileSizeEx(f->h, &s); return s.QuadPart; }
void f_close(File *f) { CloseHandle(f->h); free(f); }

static wchar_t *wide_text(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)n);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
int run_command(const char *const *argv) {
    Buf b = {0};
    for (int i = 0; argv[i]; i++) buf_fmt(&b, "%s\"%s\"", i ? " " : "", argv[i]);
    int n = MultiByteToWideChar(CP_UTF8, 0, b.v, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)n);
    MultiByteToWideChar(CP_UTF8, 0, b.v, -1, w, n);
    mem_free(b.v);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    bool ok = CreateProcessW(NULL, w, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(w);
    if (!ok) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}
struct Proc { HANDLE process, in, out; char buf[4096]; DWORD n, at; };
Proc *proc_start(const char *const *argv) {
    Buf b = {0};
    for (int i = 0; argv[i]; i++) buf_fmt(&b, "%s\"%s\"", i ? " " : "", argv[i]);
    wchar_t *w = wide_text(b.v);
    mem_free(b.v);
    SECURITY_ATTRIBUTES share = { sizeof share, NULL, TRUE };
    HANDLE in_r, in_w, out_r, out_w;
    if (!CreatePipe(&in_r, &in_w, &share, 0)) { free(w); return NULL; }
    if (!CreatePipe(&out_r, &out_w, &share, 0)) { CloseHandle(in_r); CloseHandle(in_w); free(w); return NULL; }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &share, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in_r, .hStdOutput = out_w, .hStdError = nul };
    PROCESS_INFORMATION pi;
    bool ok = CreateProcessW(NULL, w, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(w); CloseHandle(in_r); CloseHandle(out_w); CloseHandle(nul);
    if (!ok) { CloseHandle(in_w); CloseHandle(out_r); return NULL; }
    CloseHandle(pi.hThread);
    Proc *p = calloc(1, sizeof *p);
    p->process = pi.hProcess; p->in = in_w; p->out = out_r;
    return p;
}
bool proc_say(Proc *p, const char *text) { DWORD put = 0, n = (DWORD)strlen(text); return WriteFile(p->in, text, n, &put, NULL) && put == n; }
static int proc_byte(Proc *p) {
    if (p->at == p->n) { p->at = p->n = 0; if (!ReadFile(p->out, p->buf, sizeof p->buf, &p->n, NULL) || !p->n) { p->n = 0; return -1; } }
    return (u8)p->buf[p->at++];
}
void proc_kill(Proc *p) { TerminateProcess(p->process, 1); }
void proc_free(Proc *p) { TerminateProcess(p->process, 0); CloseHandle(p->process); CloseHandle(p->in); CloseHandle(p->out); free(p); }
#else
bool file_exists(const char *p) { struct stat s; return p && !stat(p, &s) && S_ISREG(s.st_mode); }
i64 file_time(const char *p) { struct stat s; return p && !stat(p, &s) ? (i64)s.st_mtim.tv_sec * 1000000000 + s.st_mtim.tv_nsec : 0; }
bool dir_exists(const char *p) { struct stat s; return p && !stat(p, &s) && S_ISDIR(s.st_mode); }
static bool make_dir(const char *p) { return !mkdir(p, 0777); }
bool file_delete(const char *p) { return !unlink(p); }
bool file_rename(const char *a, const char *b) { return !rename(a, b); }
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
StrList dir_list(const char *path) {
    StrList l = {0};
    DIR *d = opendir(path);
    if (!d) return l;
    for (struct dirent *e; (e = readdir(d));) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) PUSH(l, str_dup(e->d_name));
    closedir(d);
    if (l.n) qsort(l.v, (size_t)l.n, sizeof *l.v, cmp_str);
    return l;
}
bool path_is_abs(const char *p) { return p[0] == '/'; }
char *path_full(const char *p) {
    char cwd[PATH_MAX];
    char *s = p[0] == '/' ? str_dup(p) : path_join(getcwd(cwd, sizeof cwd) ? cwd : "/", p);
    char *out = mem(strlen(s) + 2);
    size_t n = 0;
    for (char *q = s; *q;) {
        while (*q == '/') q++;
        size_t k = strcspn(q, "/");
        if (!k) break;
        if (k == 2 && q[0] == '.' && q[1] == '.') { while (n && out[--n] != '/') {} out[n] = 0; }
        else if (!(k == 1 && q[0] == '.')) { out[n++] = '/'; memcpy(out + n, q, k); n += k; out[n] = 0; }
        q += k;
    }
    if (!n) strcpy(out, "/");
    mem_free(s);
    return out;
}
char *exe_dir(void) { char b[PATH_MAX]; ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1); if (n <= 0) return str_dup("."); b[n] = 0; return path_dir(b); }
char *home_dir(void) { const char *h = getenv("HOME"); return str_dup(h ? h : "."); }

struct File { int fd; };
File *f_open(const char *path, const char *mode) {
    int fd = open(path, mode[0] == 'a' ? O_WRONLY | O_CREAT | O_APPEND : mode[0] == 'w' ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0666);
    if (fd < 0) fail("cannot open %s: %s", path, strerror(errno));
    File *f = malloc(sizeof *f); f->fd = fd; return f;
}
void f_read(File *f, i64 off, void *dst, size_t n) {
    while (n) {
        ssize_t k = pread(f->fd, dst, MIN(n, (size_t)1 << 30), off);
        if (k <= 0) fail("unexpected end of file (or a read error)");
        dst = (char *)dst + k; off += k; n -= (size_t)k;
    }
}
void f_write(File *f, const void *src, size_t n) {
    while (n) {
        ssize_t k = write(f->fd, src, MIN(n, (size_t)1 << 30));
        if (k <= 0) { int e = errno; close(f->fd); free(f); fail("cannot write: %s", strerror(e)); }
        src = (const char *)src + k; n -= (size_t)k;
    }
}
i64 f_size(File *f) { struct stat s; return fstat(f->fd, &s) ? 0 : (i64)s.st_size; }
void f_close(File *f) { close(f->fd); free(f); }

int run_command(const char *const *argv) {
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) { execvp(argv[0], (char *const *)argv); _exit(127); }
    int s = 0;
    waitpid(p, &s, 0);
    int code = WIFEXITED(s) ? WEXITSTATUS(s) : 1;
    return code == 127 ? -1 : code;
}
struct Proc { pid_t pid; int in, out, n, at; char buf[4096]; };
Proc *proc_start(const char *const *argv) {
    int in[2], out[2], sign[2];                                 /* sign: closed by a start that worked, the error number of one that did not */
    signal(SIGPIPE, SIG_IGN);
    if (pipe2(in, O_CLOEXEC)) return NULL;
    if (pipe2(out, O_CLOEXEC)) { close(in[0]); close(in[1]); return NULL; }
    if (pipe2(sign, O_CLOEXEC)) { close(in[0]); close(in[1]); close(out[0]); close(out[1]); return NULL; }
    pid_t pid = fork();
    if (!pid) {
        dup2(in[0], 0); dup2(out[1], 1);
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) dup2(nul, 2);
        execvp(argv[0], (char *const *)argv);
        int e = errno;
        if (write(sign[1], &e, sizeof e)) {}
        _exit(127);
    }
    close(in[0]); close(out[1]); close(sign[1]);
    int e = 0;
    bool bad = pid < 0 || read(sign[0], &e, sizeof e) > 0;
    close(sign[0]);
    if (bad) { close(in[1]); close(out[0]); if (pid > 0) waitpid(pid, NULL, 0); return NULL; }
    Proc *p = calloc(1, sizeof *p);
    p->pid = pid; p->in = in[1]; p->out = out[0];
    return p;
}
bool proc_say(Proc *p, const char *text) { size_t n = strlen(text); return write(p->in, text, n) == (ssize_t)n; }
static int proc_byte(Proc *p) {
    if (p->at == p->n) { p->at = 0; p->n = (int)read(p->out, p->buf, sizeof p->buf); if (p->n <= 0) { p->n = 0; return -1; } }
    return (u8)p->buf[p->at++];
}
void proc_kill(Proc *p) { kill(p->pid, SIGKILL); }
void proc_free(Proc *p) { kill(p->pid, SIGKILL); waitpid(p->pid, NULL, 0); close(p->in); close(p->out); free(p); }
#endif
char *proc_line(Proc *p) {
    size_t n = 0, cap = 256;
    char *s = malloc(cap);
    for (int c; (c = proc_byte(p)) >= 0;) {
        if (c == '\n') { while (n && s[n - 1] == '\r') n--; s[n] = 0; return s; }
        if (n + 2 > cap) s = realloc(s, cap *= 2);
        s[n++] = (char)c;
    }
    free(s);
    return NULL;
}

i64 file_size(const char *p) { File *f = f_open(p, "r"); i64 n = f_size(f); f_close(f); return n; }
u8 *file_read(const char *path, size_t *n) {
    File *f = f_open(path, "r");
    size_t k = (size_t)f_size(f);
    u8 *p = mem_raw(k + 1);
    f_read(f, 0, p, k);
    p[k] = 0;
    f_close(f);
    if (n) *n = k;
    return p;
}
void file_write(const char *path, const void *data, size_t n) { File *f = f_open(path, "w"); f_write(f, data, n); f_close(f); }
void file_copy(const char *a, const char *b) { size_t n; u8 *p = file_read(a, &n); file_write(b, p, n); mem_free(p); }
void make_dirs(const char *path) {
    if (dir_exists(path)) return;
    char *up = path_dir(path);
    if (strcmp(up, path) && *up) make_dirs(up);
    mem_free(up);
    if (!make_dir(path) && !dir_exists(path)) fail("cannot create the folder %s", path);
}
static bool is_sep(char c) { return c == '/' || c == '\\'; }
#ifdef _WIN32
#define SEP(c) is_sep(c)
#else
#define SEP(c) ((void)is_sep, (c) == '/')
#endif
char *path_join(const char *a, const char *b) {
    size_t n = strlen(a);
    return str_fmt("%s%s%s", a, !n || SEP(a[n - 1]) ? "" : "/", b);
}
const char *path_name(const char *p) {
    const char *r = p;
    for (const char *q = p; *q; q++) if (SEP(*q) && q[1]) r = q + 1;
    return r;
}
char *path_dir(const char *p) {
    const char *b = path_name(p);
    size_t n = (size_t)(b - p);
    while (n > 1 && SEP(p[n - 1]) && !(n == 3 && p[1] == ':')) n--;
    return n ? str_dupn(p, n) : str_dup(".");
}
char *path_stem(const char *p) {
    const char *b = path_name(p), *dot = strrchr(b, '.');
    return dot && dot != b ? str_dupn(b, (size_t)(dot - b)) : str_dup(b);
}

/* ================================================================================================= log */
void (*log_hook)(const char *line);
static File *log_file;
static Mutex log_lock =
#ifdef _WIN32
    { SRWLOCK_INIT };
#else
    { PTHREAD_MUTEX_INITIALIZER };
#endif
static char *log_path;
bool log_file_open(void) { return log_file != NULL; }
/* lines are added to the end of the file; calling it again with the same path changes nothing */
void log_to_file(const char *path) {
    mutex_lock(&log_lock);
    if (!log_path || strcmp(log_path, path)) {
        if (log_file) { f_close(log_file); log_file = NULL; }
        free(log_path);
        log_path = strdup(path);
        Guard g;
        if (TRY(&g)) {
            log_file = f_open(path, "a");
            guard_ok(&g);
            char t[64]; time_stamp(t, "---- %Y-%m-%d %H:%M:%S ----\n");
            f_write(log_file, t, strlen(t));
        } else { free(log_path); log_path = NULL; }
    }
    mutex_unlock(&log_lock);
}
void log_line(const char *fmt, ...) {
    char text[4096];
    va_list a; va_start(a, fmt); vsnprintf(text, sizeof text, fmt, a); va_end(a);
    mutex_lock(&log_lock);
    fprintf(stderr, "%s\n", text);
    if (log_file) {
        char t[32]; time_stamp(t, "%H:%M:%S ");
        f_write(log_file, t, strlen(t)); f_write(log_file, text, strlen(text)); f_write(log_file, "\n", 1);
    }
    mutex_unlock(&log_lock);
    if (log_hook) log_hook(text);
}
