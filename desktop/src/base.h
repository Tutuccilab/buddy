/* base.h - memory, errors, strings, files, threads: everything the rest of the program needs from the system. */
#ifndef BASE_H
#define BASE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <setjmp.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define TLS __thread
#ifdef __GNUC__
#define PRINTF(a, b) __attribute__((format(gnu_printf, a, b)))
#else
#define PRINTF(a, b)
#endif

/* ---- errors -------------------------------------------------------------------------------------
   fail() ends the current TRY block. Everything allocated inside that block is freed, so an error in a step
   never leaks the image stacks it was working on. After a block that succeeds the memory stays valid.

       Guard g;
       if (TRY(&g)) { work(); guard_ok(&g); }
       else         { show(g.message); }                                                                     */
typedef struct MemHead MemHead;
typedef struct Guard {
    jmp_buf env;
    struct Guard *up;
    MemHead *first;            /* allocations made inside the block */
    void *lock;
    char message[2048];
} Guard;

void guard_enter(Guard *g);
void guard_ok(Guard *g);
#define TRY(g) (guard_enter(g), setjmp((g)->env) == 0)
_Noreturn void fail(const char *fmt, ...) PRINTF(1, 2);
void check_cancel(void);                /* fails with "stopped" when cancel_requested is set */
extern volatile int cancel_requested;

/* ---- memory (never returns NULL; zeroed, 64-byte aligned) ---- */
void *mem(size_t bytes);                /* zeroed */
void *mem_raw(size_t bytes);            /* not zeroed */
void *mem_grow(void *p, size_t old_bytes, size_t new_bytes);
void mem_free(void *p);
void mem_disown(void *p);                                  /* takes it out of its TRY block: only mem_free() frees it */
#define NEW(T, n) ((T *)mem(sizeof(T) * (size_t)(n)))
#define NEW_RAW(T, n) ((T *)mem_raw(sizeof(T) * (size_t)(n)))

/* growable array: struct { T *v; int n, cap; } */
#define PUSH(a, x) do { \
        if ((a).n == (a).cap) { \
            int c_ = (a).cap ? (a).cap * 2 : 16; \
            (a).v = mem_grow((a).v, sizeof(*(a).v) * (size_t)(a).cap, sizeof(*(a).v) * (size_t)c_); \
            (a).cap = c_; \
        } \
        (a).v[(a).n++] = (x); \
    } while (0)

/* ---- strings (UTF-8) ---- */
char *str_dup(const char *s);
char *str_dupn(const char *s, size_t n);
char *str_fmt(const char *fmt, ...) PRINTF(1, 2);
bool str_eq(const char *a, const char *b);
bool str_eqi(const char *a, const char *b);
bool str_starts(const char *s, const char *prefix);
bool str_ends(const char *s, const char *suffix);
bool str_endsi(const char *s, const char *suffix);
char *str_trim(const char *s);

typedef struct { char *v; size_t n, cap; } Buf;            /* text / byte builder, always 0-terminated */
void buf_add(Buf *b, const void *data, size_t n);
void buf_str(Buf *b, const char *s);
void buf_fmt(Buf *b, const char *fmt, ...) PRINTF(2, 3);
char *py_repr(double v, char out[40]);                     /* a float as Python writes it: 0.1, 50.0, 1e-07 */

/* ---- files ---- */
typedef struct { char **v; int n, cap; } StrList;
bool file_exists(const char *path);
bool dir_exists(const char *path);
i64 file_size(const char *path);
i64 file_time(const char *path);                           /* when the file was last written (for comparing only); 0 = unknown */
void make_dirs(const char *path);
u8 *file_read(const char *path, size_t *n);                /* 0-terminated */
void file_write(const char *path, const void *data, size_t n);
void file_copy(const char *from, const char *to);
bool file_delete(const char *path);
bool file_rename(const char *from, const char *to);
StrList dir_list(const char *path);                        /* names, sorted; without . and .. */
char *path_join(const char *a, const char *b);
char *path_dir(const char *path);
const char *path_name(const char *path);                   /* points into path */
char *path_stem(const char *path);
bool path_is_abs(const char *path);
char *path_full(const char *path);                         /* absolute, without . and .. */
char *exe_dir(void);
char *home_dir(void);

typedef struct File File;                                  /* 64-bit offsets, UTF-8 names */
File *f_open(const char *path, const char *mode);
void f_read(File *f, i64 offset, void *dst, size_t n);     /* fails on a short read; safe from several threads */
void f_write(File *f, const void *src, size_t n);
i64 f_size(File *f);
void f_close(File *f);

/* ---- threads ---- */
typedef struct Mutex Mutex;
Mutex *mutex_new(void);
void mutex_lock(Mutex *m);
void mutex_unlock(Mutex *m);
void thread_start(void (*fn)(void *), void *arg);
void parallel_for(int n, void (*fn)(void *ctx, int i), void *ctx);   /* i = 0..n-1 on all cores */
void parallel_draw(int n, void (*fn)(void *ctx, int i), void *ctx);  /* the same for the window: when the analysis uses the cores it
                                                                        does not wait for them but works alone. fn may not fail() */
int cpu_count(void);
double now(void);                                          /* seconds */
void sleep_ms(int ms);
void time_stamp(char out[32], const char *fmt);            /* strftime of the local time */
int run_command(const char *const *argv);                  /* without a console window; -1 = not found */
/* a program that keeps running and is talked to line by line; what it writes to stderr is thrown away */
typedef struct Proc Proc;
Proc *proc_start(const char *const *argv);                 /* NULL: not found */
bool proc_say(Proc *p, const char *text);                  /* false: it has ended */
char *proc_line(Proc *p);                                  /* waits for its next line (malloc); NULL: it has ended */
void proc_kill(Proc *p);                                   /* from any thread; proc_line then returns NULL */
void proc_free(Proc *p);

/* ---- log ---- */
void log_line(const char *fmt, ...) PRINTF(1, 2);          /* to stderr, the log file and log_hook */
extern void (*log_hook)(const char *line);
void log_to_file(const char *path);                        /* lines are added at the end of the file */
bool log_file_open(void);
#endif
