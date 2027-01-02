/* cuda_emu.c - stands in for the NVIDIA driver in the tests, on a computer without a card.

   Built as a shared library and given to the program with BUDDY_CUDA_LIB, it exports the functions of the driver that
   cuda.c loads, with the same names and parameters. "Memory of the card" is malloc, and a kernel launch runs the C code
   of src/cuda_kernels.c for every thread of the grid. So everything of cuda.c runs as it would with a card.

   It is strict where the real driver is: a context must be current on the calling thread, copies must stay inside an
   allocation, grids and blocks have the real limits, and the parameters of a launch are read with the sizes that the
   PTX text (the real one, cuda_ptx.c) declares for that kernel.

   For the tests:  emu_fail("cuMemAlloc_v2", 3, 2) lets the third call from now on return error 2 (-n: every call from
   the n-th on); emu_counts() tells what is allocated. Environment: CUDA_EMU_MB (memory of the card), CUDA_EMU_DEVICES,
   CUDA_EMU_CAPABILITY (e.g. 35), CUDA_EMU_BROKEN=1 (the convolution leaves out a thread: wrong results),
   CUDA_EMU_FAIL="name,n,code".

   gcc -O3 -march=native -shared -fPIC tests/cuda_emu.c -o libcuda_emu.so -lpthread -lm */
#define _GNU_SOURCE
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

__thread unsigned emu_tid_x, emu_ntid_x, emu_ctaid_x, emu_ctaid_y;
#define CUDA_EMU
#include "../src/cuda_kernels.c"

#ifdef _WIN32
#define API __declspec(dllexport)
#else
#define API __attribute__((visibility("default")))
#endif
typedef int CUresult;
typedef int CUdevice;
typedef unsigned long long CUdeviceptr;
typedef void Kernel(CUDA_PARAMS);
typedef struct { char name[40]; int params, size[32]; Kernel *run; } Entry;
typedef struct { void *p; size_t bytes; } Alloc;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static Alloc *allocs; static int n_allocs, cap_allocs;
static size_t used_bytes, peak_bytes, limit_bytes;
static Entry entries[32]; static int n_entries;
static int module_loaded, context_alive, contexts_made, leaked_at_destroy, launches, wrong_calls;
static __thread int current_depth;
static struct { char name[40]; long n; int code; } failure;
static int the_context, the_module;

/* ---- for the tests ---- */
API void emu_fail(const char *name, long n, int code) { pthread_mutex_lock(&mu); snprintf(failure.name, sizeof failure.name, "%s", name ? name : ""); failure.n = n; failure.code = code; pthread_mutex_unlock(&mu); }
API void emu_counts(long long *live, long long *bytes, long long *peak, long long *leaked, long long *wrong, long long *n_launches) {
    pthread_mutex_lock(&mu);
    if (live) *live = n_allocs;
    if (bytes) *bytes = (long long)used_bytes;
    if (peak) *peak = (long long)peak_bytes;
    if (leaked) *leaked = leaked_at_destroy;
    if (wrong) *wrong = wrong_calls;
    if (n_launches) *n_launches = launches;
    pthread_mutex_unlock(&mu);
}
API void emu_limit(long long bytes) { pthread_mutex_lock(&mu); limit_bytes = (size_t)bytes; peak_bytes = used_bytes; pthread_mutex_unlock(&mu); }

static int injected(const char *name) {
    int r = 0;
    pthread_mutex_lock(&mu);
    if (failure.code && !strcmp(failure.name, name)) {
        if (failure.n < 0) { if (++failure.n == 0) failure.n = -1, r = failure.code; }
        else if (--failure.n == 0) { r = failure.code; failure.code = 0; }
    }
    pthread_mutex_unlock(&mu);
    return r;
}
__attribute__((constructor)) static void read_environment(void) {
    const char *e = getenv("CUDA_EMU_FAIL");
    char name[40]; long n; int code;
    if (e && sscanf(e, "%39[^,],%ld,%d", name, &n, &code) == 3) emu_fail(name, n, code);
}
static int wrong(int code) { __atomic_add_fetch(&wrong_calls, 1, __ATOMIC_RELAXED); return code; }
#define ENTER(name) do { int f_ = injected(name); if (f_) return f_; } while (0)
#define NEED_CONTEXT do { if (!context_alive || current_depth < 1) return wrong(201); } while (0)
static Alloc *find(const void *p, size_t bytes) {            /* the allocation that holds p .. p + bytes */
    for (int i = 0; i < n_allocs; i++)
        if ((const char *)p >= (char *)allocs[i].p && (const char *)p + bytes <= (char *)allocs[i].p + allocs[i].bytes) return &allocs[i];
    return NULL;
}

/* ---- start ---- */
API CUresult cuInit(unsigned flags) {
    ENTER("cuInit");
    if (flags) return wrong(1);
    const char *e = getenv("CUDA_EMU_MB");
    if (!limit_bytes) limit_bytes = (size_t)(e ? atof(e) : 8192) << 20;
    return 0;
}
API CUresult cuDriverGetVersion(int *v) { ENTER("cuDriverGetVersion"); *v = 11080; return 0; }
API CUresult cuDeviceGetCount(int *n) { ENTER("cuDeviceGetCount"); const char *e = getenv("CUDA_EMU_DEVICES"); *n = e ? atoi(e) : 1; return 0; }
API CUresult cuDeviceGet(CUdevice *d, int i) { ENTER("cuDeviceGet"); if (i < 0) return wrong(101); *d = 7 + i; return 0; }
API CUresult cuDeviceGetName(char *name, int len, CUdevice d) { ENTER("cuDeviceGetName"); if (d < 7) return wrong(101); snprintf(name, (size_t)len, "Emulated card %d", d - 7); return 0; }
API CUresult cuDeviceTotalMem_v2(size_t *bytes, CUdevice d) { ENTER("cuDeviceTotalMem_v2"); if (d < 7) return wrong(101); *bytes = limit_bytes; return 0; }
API CUresult cuDeviceGetAttribute(int *v, int attribute, CUdevice d) {
    ENTER("cuDeviceGetAttribute");
    if (d < 7) return wrong(101);
    const char *e = getenv("CUDA_EMU_CAPABILITY");
    int c = e ? atoi(e) : 61;
    if (attribute == 75) *v = c / 10; else if (attribute == 76) *v = c % 10; else return wrong(1);
    return 0;
}
API CUresult cuCtxCreate_v2(void **ctx, unsigned flags, CUdevice d) {
    ENTER("cuCtxCreate_v2");
    if (d < 7 || flags > 31 || context_alive) return wrong(1);
    context_alive = 1; contexts_made++; current_depth = 1;
    *ctx = &the_context;
    return 0;
}
API CUresult cuCtxDestroy_v2(void *ctx) {
    ENTER("cuCtxDestroy_v2");
    if (ctx != &the_context || !context_alive) return wrong(201);
    pthread_mutex_lock(&mu);
    leaked_at_destroy += n_allocs;
    for (int i = 0; i < n_allocs; i++) free(allocs[i].p);
    n_allocs = 0; used_bytes = 0; context_alive = 0; module_loaded = 0;
    pthread_mutex_unlock(&mu);
    return 0;
}
API CUresult cuCtxPushCurrent_v2(void *ctx) { ENTER("cuCtxPushCurrent_v2"); if (ctx != &the_context || !context_alive) return wrong(201); current_depth++; return 0; }
API CUresult cuCtxPopCurrent_v2(void **ctx) { ENTER("cuCtxPopCurrent_v2"); if (current_depth < 1) return wrong(201); current_depth--; if (ctx) *ctx = &the_context; return 0; }
API CUresult cuCtxSynchronize(void) { ENTER("cuCtxSynchronize"); NEED_CONTEXT; return 0; }

/* ---- the module: the kernels and their parameters are read from the PTX text ---- */
#define ROW(name) { #name, name },
static const struct { const char *name; Kernel *run; } table[] = { CUDA_KERNELS(ROW) };
API CUresult cuModuleLoadDataEx(void **module, const void *image, unsigned n_options, int *options, void **values) {
    char *log = NULL; size_t log_bytes = 0;
    for (unsigned i = 0; i < n_options; i++) { if (options[i] == 5) log = values[i]; else if (options[i] == 6) log_bytes = (size_t)(uintptr_t)values[i]; else return wrong(1); }
    int f = injected("cuModuleLoadDataEx");
    if (f) { if (log && log_bytes) snprintf(log, log_bytes, "ptxas application ptx input, line 9; error   : emulated\nptxas fatal   : Ptx assembly aborted due to errors\n"); return f; }
    NEED_CONTEXT;
    const char *t = image;
    if (!strstr(t, ".version") || !strstr(t, ".target sm_") || !strstr(t, ".address_size 64")) return 218;
    if (strstr(t, ".extern")) return 218;
    n_entries = 0;
    for (const char *e = t; (e = strstr(e, ".entry ")) != NULL; ) {
        Entry *en = &entries[n_entries];
        e += 7;
        size_t len = strcspn(e, "(\n ");
        if (len >= sizeof en->name || n_entries >= 31) return 218;
        memcpy(en->name, e, len); en->name[len] = 0; en->params = 0; en->run = NULL;
        const char *end = strchr(e, ')');
        if (!end) return 218;
        for (const char *q = e; (q = strstr(q, ".param ")) != NULL && q < end; q += 7) {
            const char *ty = q + 7;
            int size = !strncmp(ty, ".u64", 4) || !strncmp(ty, ".s64", 4) || !strncmp(ty, ".b64", 4) || !strncmp(ty, ".f64", 4) ? 8 : !strncmp(ty, ".u32", 4) || !strncmp(ty, ".s32", 4) || !strncmp(ty, ".b32", 4) || !strncmp(ty, ".f32", 4) ? 4 : 0;
            if (!size || en->params >= 32) return 218;
            en->size[en->params++] = size;
        }
        for (int i = 0; i < (int)(sizeof table / sizeof table[0]); i++) if (!strcmp(table[i].name, en->name)) en->run = table[i].run;
        n_entries++;
        e = end;
    }
    module_loaded = 1;
    *module = &the_module;
    return 0;
}
API CUresult cuModuleGetFunction(void **fn, void *module, const char *name) {
    ENTER("cuModuleGetFunction");
    NEED_CONTEXT;
    if (module != &the_module || !module_loaded) return wrong(400);
    for (int i = 0; i < n_entries; i++) if (!strcmp(entries[i].name, name)) { *fn = &entries[i]; return 0; }
    return 500;
}

/* ---- memory ---- */
API CUresult cuMemGetInfo_v2(size_t *free_bytes, size_t *total) {
    ENTER("cuMemGetInfo_v2");
    NEED_CONTEXT;
    pthread_mutex_lock(&mu);
    *total = limit_bytes; *free_bytes = limit_bytes > used_bytes ? limit_bytes - used_bytes : 0;
    pthread_mutex_unlock(&mu);
    return 0;
}
API CUresult cuMemAlloc_v2(CUdeviceptr *p, size_t bytes) {
    ENTER("cuMemAlloc_v2");
    NEED_CONTEXT;
    if (!bytes || !p) return wrong(1);
    pthread_mutex_lock(&mu);
    if (used_bytes + bytes > limit_bytes) { pthread_mutex_unlock(&mu); return 2; }
    void *v = malloc(bytes);                                 /* the exact size: the sanitizer sees every step outside */
    if (!v) { pthread_mutex_unlock(&mu); return 2; }
    memset(v, 0xff, bytes);                                  /* not-a-number: what is not computed shows in the results */
    if (n_allocs == cap_allocs) allocs = realloc(allocs, sizeof(Alloc) * (size_t)(cap_allocs = cap_allocs ? cap_allocs * 2 : 256));
    allocs[n_allocs++] = (Alloc){ v, bytes };
    used_bytes += bytes; if (used_bytes > peak_bytes) peak_bytes = used_bytes;
    pthread_mutex_unlock(&mu);
    *p = (CUdeviceptr)(uintptr_t)v;
    return 0;
}
API CUresult cuMemFree_v2(CUdeviceptr p) {
    ENTER("cuMemFree_v2");
    NEED_CONTEXT;
    pthread_mutex_lock(&mu);
    Alloc *a = find((void *)(uintptr_t)p, 1);
    if (!a || a->p != (void *)(uintptr_t)p) { pthread_mutex_unlock(&mu); return wrong(1); }
    used_bytes -= a->bytes; free(a->p); *a = allocs[--n_allocs];
    pthread_mutex_unlock(&mu);
    return 0;
}
API CUresult cuMemcpyHtoD_v2(CUdeviceptr to, const void *from, size_t bytes) {
    ENTER("cuMemcpyHtoD_v2");
    NEED_CONTEXT;
    pthread_mutex_lock(&mu); Alloc *a = find((void *)(uintptr_t)to, bytes); pthread_mutex_unlock(&mu);
    if (!a) return wrong(1);
    memcpy((void *)(uintptr_t)to, from, bytes);
    return 0;
}
API CUresult cuMemcpyDtoH_v2(void *to, CUdeviceptr from, size_t bytes) {
    ENTER("cuMemcpyDtoH_v2");
    NEED_CONTEXT;
    pthread_mutex_lock(&mu); Alloc *a = find((void *)(uintptr_t)from, bytes); pthread_mutex_unlock(&mu);
    if (!a) return wrong(1);
    memcpy(to, (void *)(uintptr_t)from, bytes);
    return 0;
}

/* ---- launch: every block of the grid, on all cores ---- */
typedef struct { Entry *e; unsigned gx, gy, bx; uint64_t p[CUDA_POINTERS]; int v[CUDA_NUMBERS]; long next; int skip; } Launch;
static void *worker(void *ctx) {
    Launch *l = ctx;
    long blocks = (long)l->gx * l->gy;
    for (;;) {
        long first = __atomic_fetch_add(&l->next, 4, __ATOMIC_RELAXED);
        if (first >= blocks) break;
        for (long i = first; i < first + 4 && i < blocks; i++) {
            emu_ctaid_x = (unsigned)(i % l->gx); emu_ctaid_y = (unsigned)(i / l->gx); emu_ntid_x = l->bx;
            for (unsigned t = 0; t < l->bx; t++) {
                if (l->skip && i == 0 && t == 3) continue;
                emu_tid_x = t;
                l->e->run((const float *)(uintptr_t)l->p[0], (const float *)(uintptr_t)l->p[1], (float *)(uintptr_t)l->p[2], (const float *)(uintptr_t)l->p[3], (const float *)(uintptr_t)l->p[4],
                          l->v[0], l->v[1], l->v[2], l->v[3], l->v[4], l->v[5], l->v[6], l->v[7], l->v[8], l->v[9], l->v[10]);
            }
        }
    }
    return NULL;
}
API CUresult cuLaunchKernel(void *f, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz, unsigned shared_bytes, void *stream, void **params, void **extra) {
    ENTER("cuLaunchKernel");
    NEED_CONTEXT;
    Entry *e = f;
    if (e < entries || e >= entries + n_entries) return wrong(400);
    if (!gx || !gy || !gz || !bx || !by || !bz || gx > 2147483647u || gy > 65535 || gz > 65535 || bx > 1024 || by > 1024 || bz > 64 || (uint64_t)bx * by * bz > 1024) return wrong(1);
    if (gz != 1 || by != 1 || bz != 1 || shared_bytes || stream || extra || !params) return wrong(1);       /* what the emulator can do */
    if (!e->run || e->params != CUDA_POINTERS + CUDA_NUMBERS) return wrong(1);
    Launch l = { .e = e, .gx = gx, .gy = gy, .bx = bx };
    for (int i = 0; i < e->params; i++) {                    /* as the driver does: as many bytes as the kernel declares */
        if (e->size[i] != (i < CUDA_POINTERS ? 8 : 4)) return wrong(1);
        if (i < CUDA_POINTERS) memcpy(&l.p[i], params[i], 8); else memcpy(&l.v[i - CUDA_POINTERS], params[i], 4);
    }
    l.skip = getenv("CUDA_EMU_BROKEN") && !strcmp(e->name, "k_conv");
    __atomic_add_fetch(&launches, 1, __ATOMIC_RELAXED);
    long blocks = (long)gx * gy;
    static int cores;
    if (!cores) { const char *c = getenv("CUDA_EMU_THREADS"); cores = c ? atoi(c) : 4; if (cores < 1) cores = 1; if (cores > 16) cores = 16; }
    unsigned save[4] = { emu_tid_x, emu_ntid_x, emu_ctaid_x, emu_ctaid_y };
    if (blocks < 8 || cores == 1) worker(&l);
    else {
        pthread_t th[16];
        for (int i = 1; i < cores; i++) pthread_create(&th[i], NULL, worker, &l);
        worker(&l);
        for (int i = 1; i < cores; i++) pthread_join(th[i], NULL);
    }
    emu_tid_x = save[0]; emu_ntid_x = save[1]; emu_ctaid_x = save[2]; emu_ctaid_y = save[3];
    return 0;
}
