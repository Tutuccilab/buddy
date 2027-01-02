/* cuda.c - the networks on an NVIDIA card.

   Only the graphics driver is used: nvcuda.dll (Windows) or libcuda.so.1 (Linux) is loaded when the program runs, and
   when it is not there the program works without it. The operations are small programs for the card (cuda_kernels.c),
   kept as text in cuda_ptx.c; the driver compiles that text for the card it finds. Any card from the GTX 750 / 900
   series on ("compute capability 5.0") with a driver from 2015 or later should do.

   When anything goes wrong on the card, the card is switched off until the program ends, one line goes to the log and
   cuda_run returns false: nn_run then computes the same on the processor.

   BUDDY_CUDA_LIB = another library to load in place of the driver (the tests put an emulator there). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define CUDAAPI __stdcall
#else
#include <dlfcn.h>
#define CUDAAPI
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "cuda.h"
#include "cuda_kernels.h"

void nn_out_size(const Op *o, int h, int w, int *H, int *W);       /* nn.c */
void nn_last_use(const Net *n, int last[256]);

/* ================================================================================================= the driver */
/* The few declarations of NVIDIA's cuda.h that are needed, with the names the library really exports (several have
   the ending _v2; the names without it are older functions with other parameters). */
typedef int CUresult;                                       /* an enum; 0 = success */
typedef int CUdevice;
typedef struct CUctx_st *CUcontext;
typedef struct CUmod_st *CUmodule;
typedef struct CUfunc_st *CUfunction;
typedef struct CUstream_st *CUstream;
#if defined(_WIN64) || defined(__LP64__)
typedef unsigned long long CUdeviceptr;
#else
typedef unsigned int CUdeviceptr;
#endif
enum { CU_OUT_OF_MEMORY = 2, CU_ATTR_CAPABILITY_MAJOR = 75, CU_ATTR_CAPABILITY_MINOR = 76, CU_JIT_ERROR_LOG_BUFFER = 5, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES = 6 };

#define DRIVER(F) \
    F(cuInit,              "cuInit",              (unsigned int flags)) \
    F(cuDriverGetVersion,  "cuDriverGetVersion",  (int *version)) \
    F(cuDeviceGetCount,    "cuDeviceGetCount",    (int *count)) \
    F(cuDeviceGet,         "cuDeviceGet",         (CUdevice *device, int ordinal)) \
    F(cuDeviceGetName,     "cuDeviceGetName",     (char *name, int len, CUdevice dev)) \
    F(cuDeviceTotalMem,    "cuDeviceTotalMem_v2", (size_t *bytes, CUdevice dev)) \
    F(cuDeviceGetAttribute, "cuDeviceGetAttribute", (int *value, int attribute, CUdevice dev)) \
    F(cuCtxCreate,         "cuCtxCreate_v2",      (CUcontext *ctx, unsigned int flags, CUdevice dev)) \
    F(cuCtxDestroy,        "cuCtxDestroy_v2",     (CUcontext ctx)) \
    F(cuCtxPushCurrent,    "cuCtxPushCurrent_v2", (CUcontext ctx)) \
    F(cuCtxPopCurrent,     "cuCtxPopCurrent_v2",  (CUcontext *ctx)) \
    F(cuCtxSynchronize,    "cuCtxSynchronize",    (void)) \
    F(cuModuleLoadDataEx,  "cuModuleLoadDataEx",  (CUmodule *module, const void *image, unsigned int n_options, int *options, void **values)) \
    F(cuModuleGetFunction, "cuModuleGetFunction", (CUfunction *fn, CUmodule module, const char *name)) \
    F(cuMemGetInfo,        "cuMemGetInfo_v2",     (size_t *free_bytes, size_t *total)) \
    F(cuMemAlloc,          "cuMemAlloc_v2",       (CUdeviceptr *p, size_t bytes)) \
    F(cuMemFree,           "cuMemFree_v2",        (CUdeviceptr p)) \
    F(cuMemcpyHtoD,        "cuMemcpyHtoD_v2",     (CUdeviceptr to, const void *from, size_t bytes)) \
    F(cuMemcpyDtoH,        "cuMemcpyDtoH_v2",     (void *to, CUdeviceptr from, size_t bytes)) \
    F(cuLaunchKernel,      "cuLaunchKernel",      (CUfunction f, unsigned int grid_x, unsigned int grid_y, unsigned int grid_z, \
                                                   unsigned int block_x, unsigned int block_y, unsigned int block_z, \
                                                   unsigned int shared_bytes, CUstream stream, void **params, void **extra))
#define POINTER(f, name, args) static CUresult (CUDAAPI *f) args;
DRIVER(POINTER)

static const char *error_name(int r) {
    switch (r) {
    case 1: return "invalid value";
    case 2: return "out of memory on the card";
    case 3: return "not initialized";
    case 100: return "no card";
    case 101: return "invalid device";
    case 200: return "invalid image";
    case 201: return "invalid context";
    case 209: return "no program for this card";
    case 214: return "memory error on the card";
    case 218: return "invalid PTX";
    case 221: return "the driver has no compiler";
    case 222: return "PTX version not supported";
    case 400: return "invalid handle";
    case 500: return "not found";
    case 700: return "illegal address";
    case 701: return "launch out of resources";
    case 702: return "launch timeout";
    case 719: return "launch failed";
    case 804: return "driver and system do not fit together";
    case 999: return "unknown error";
    default: return "error";
    }
}

/* ================================================================================================= state */
/* Multiplications in one launch of the convolution. Windows resets the driver when one launch keeps the card busy for
   2 seconds, so long work is cut up; but a launch must be large enough to keep all of the card busy (2^27, as it was
   at first, gives a launch of a dozen blocks, which leaves most of a big card idle).
   The size adapts to the card: it starts at 2^30 (well under a tenth of a second on the slowest card that can be used),
   doubles up to 2^32 while a full launch takes less than 0.1 s and halves when one takes more than 0.3 s. */
enum { WORK_START = 30, WORK_MOST = 32, WORK_LEAST = 24 };
static int work_log2 = WORK_START;
static bool work_fixed;                     /* set by cuda_measure: no adapting */
static int launches_done, launches_full;    /* of the last convolution: launches, and those of the full size */
static double launch_longest;               /* when measuring: the longest single launch */
static double conv_work;                    /* multiplications of the convolutions so far */
double cuda_multiplications(void) { return conv_work; }
static int conv_variant;                    /* which of the convolution kernels is used (see cuda_kernels.c) */
static const struct { int kernel, group; const char *name; } CONV[] = {
    { CUDA_k_conv, 8, "8 channels per thread, by tile" }, { CUDA_k_conv_g, 8, "8 channels per thread, by group" },
    { CUDA_k_conv16, 16, "16 channels per thread, by tile" }, { CUDA_k_conv16_g, 16, "16 channels per thread, by group" } };
double *cuda_clock;                         /* see cuda.h */
static double *op_seconds;                  /* when set: time per operation of the network is added here (cuda_measure) */
static struct {
    Mutex *lock;                    /* one thread at a time uses the card */
    volatile int making_lock;
    bool tried, ready, wish, told_large;
    void *lib;
    CUcontext ctx;
    CUfunction fn[CUDA_KERNEL_COUNT];
    uintptr_t session;              /* counts the contexts: weights uploaded in an older one are gone */
    char name[200], problem[900], where[200];
    int error;
} S;

static void lock(void) {
    while (__atomic_exchange_n(&S.making_lock, 1, __ATOMIC_ACQUIRE)) sleep_ms(1);
    if (!S.lock) S.lock = mutex_new();
    __atomic_store_n(&S.making_lock, 0, __ATOMIC_RELEASE);
    mutex_lock(S.lock);
}
static void unlock(void) { mutex_unlock(S.lock); }

/* remembers the first error; returns r */
static int note(int r, const char *what) {
    if (r && !S.error) { S.error = r; snprintf(S.where, sizeof S.where, "%s", what); }
    return r;
}
#define CU(call) do { int r_ = note(call, #call); if (r_) return r_; } while (0)
static void describe_error(const char *doing) {
    char *end = strchr(S.where, '(');
    snprintf(S.problem, sizeof S.problem, "%s: %.*s failed: %s (CUDA error %d)", doing, end ? (int)(end - S.where) : (int)strlen(S.where), S.where, error_name(S.error), S.error);
}
/* The card is not used any more. Call with the lock held, the context not current and S.problem filled in. */
static void switch_off(void) {
    if (S.ctx) cuCtxDestroy(S.ctx);                         /* frees everything that is still on the card */
    S.ctx = NULL; S.ready = false;
    log_line("graphics card switched off, the processor does the work from now on (%s)", S.problem);
}

/* ================================================================================================= start */
static void *lib_open(void) {
    const char *e = getenv("BUDDY_CUDA_LIB");
#ifdef _WIN32
    if (e && *e) return (void *)LoadLibraryA(e);
    wchar_t path[MAX_PATH + 16];                            /* from the system folder only, not from the folder of a document */
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n >= MAX_PATH) return NULL;
    memcpy(path + n, L"\\nvcuda.dll", sizeof L"\\nvcuda.dll");
    return (void *)LoadLibraryW(path);
#else
    if (e && *e) return dlopen(e, RTLD_NOW | RTLD_LOCAL);
    void *l = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    return l ? l : dlopen("libcuda.so", RTLD_NOW | RTLD_LOCAL);
#endif
}
static void *lib_symbol(void *lib, const char *name) {
#ifdef _WIN32
    return (void *)(uintptr_t)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}
static int start_card(void) {
    int count = 0, version = 0, best = -1, best_major = 0, best_minor = 0;
    size_t best_bytes = 0;
    char best_name[100] = "";
    CU(cuInit(0));
    CU(cuDriverGetVersion(&version));
    CU(cuDeviceGetCount(&count));
    if (count < 1) { snprintf(S.problem, sizeof S.problem, "the NVIDIA driver finds no card"); return -1; }
    for (int i = 0; i < count; i++) {                       /* the usable card with the most memory */
        CUdevice d;
        int major = 0, minor = 0;
        size_t bytes = 0;
        char name[100] = "";
        if (cuDeviceGet(&d, i) || cuDeviceGetAttribute(&major, CU_ATTR_CAPABILITY_MAJOR, d) || cuDeviceGetAttribute(&minor, CU_ATTR_CAPABILITY_MINOR, d) || cuDeviceTotalMem(&bytes, d)) continue;
        if (cuDeviceGetName(name, sizeof name - 1, d)) name[0] = 0;
        if (best < 0 || (major >= 5 && (best_major < 5 || bytes > best_bytes))) { best = i; best_major = major; best_minor = minor; best_bytes = bytes; snprintf(best_name, sizeof best_name, "%s", name); }
    }
    if (best < 0) { snprintf(S.problem, sizeof S.problem, "the NVIDIA driver gives no information about the card"); return -1; }
    snprintf(S.name, sizeof S.name, "%s%s, %.*f GB", str_starts(best_name, "NVIDIA") ? "" : "NVIDIA ", best_name[0] ? best_name : "card", best_bytes < ((size_t)10 << 30) && best_bytes % ((size_t)1 << 30) ? 1 : 0, (double)best_bytes / (double)((size_t)1 << 30));
    if (best_major < 5) { snprintf(S.problem, sizeof S.problem, "%s is too old (compute capability %d.%d, 5.0 is needed)", S.name, best_major, best_minor); return -1; }
    CUdevice dev;
    CU(cuDeviceGet(&dev, best));
    CU(cuCtxCreate(&S.ctx, 0, dev));                        /* the context is now current on this thread */
    static char text[600];
    CUmodule module = NULL;
    int options[2] = { CU_JIT_ERROR_LOG_BUFFER, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES };
    void *values[2] = { text, (void *)(uintptr_t)sizeof text };
    text[0] = 0;
    int r = note(cuModuleLoadDataEx(&module, cuda_ptx, 2, options, values), "cuModuleLoadDataEx(");
    for (int i = 0; r == 0 && i < CUDA_KERNEL_COUNT; i++) {
#define NAME(name) #name,
        static const char *const names[] = { CUDA_KERNELS(NAME) };
        r = note(cuModuleGetFunction(&S.fn[i], module, names[i]), "cuModuleGetFunction(");
    }
    CUcontext was;
    int r2 = note(cuCtxPopCurrent(&was), "cuCtxPopCurrent(");
    if (r || r2) {
        text[sizeof text - 1] = 0;
        for (char *c = text; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
        describe_error(S.name);
        if (text[0]) { size_t n = strlen(S.problem); snprintf(S.problem + n, sizeof S.problem - n, ": %s", text); }
        cuCtxDestroy(S.ctx); S.ctx = NULL;
        return -1;
    }
    size_t n = strlen(S.name);
    snprintf(S.name + n, sizeof S.name - n, " (CUDA %d.%d)", version / 1000, version % 1000 / 10);
    return 0;
}
static bool self_test(void);
bool cuda_start(void) {
    lock();
    if (S.tried) { bool r = S.ready; unlock(); return r; }
    S.tried = true;
    S.lib = lib_open();
    if (!S.lib) snprintf(S.problem, sizeof S.problem, "no NVIDIA graphics driver on this computer");
    else {
        const char *missing = NULL;
#define LOAD(f, name, args) if (!(f = lib_symbol(S.lib, name)) && !missing) missing = name;
        DRIVER(LOAD)
        if (missing) snprintf(S.problem, sizeof S.problem, "the NVIDIA driver is too old (it has no %s)", missing);
        else {
            S.error = 0;
            int r = start_card();
            if (r > 0) describe_error("the NVIDIA driver does not start");
            if (r == 0) { S.session++; S.ready = true; }
        }
    }
    unlock();
    if (!S.ready) return false;
    double t = now();
    if (!self_test()) return false;
    log_line("graphics card: %s, test passed in %.2f s", S.name, now() - t);
    return true;
}
void cuda_enable(bool on) { S.wish = on; }
bool cuda_on(void) { return S.wish && S.ready; }
bool cuda_ready(void) { return S.ready; }
const char *cuda_name(void) { return S.name; }
const char *cuda_problem(void) { return S.problem; }

/* ================================================================================================= memory on the card */
/* Buffers that are no longer needed wait in `spare` for the next feature map of about their size, because asking the
   driver for memory is slow. When the card is full they are given back first. */
typedef struct { CUdeviceptr p; size_t bytes; } Block;
typedef struct { Block map[256], spare[24]; int spares; } Blocks;

static void blocks_free_spare(Blocks *m) {
    for (int i = 0; i < m->spares; i++) note(cuMemFree(m->spare[i].p), "cuMemFree(");
    m->spares = 0;
}
static int block_get(Blocks *m, size_t bytes, Block *b) {
    int best = -1;
    for (int i = 0; i < m->spares; i++)
        if (m->spare[i].bytes >= bytes && m->spare[i].bytes / 2 <= bytes && (best < 0 || m->spare[i].bytes < m->spare[best].bytes)) best = i;
    if (best >= 0) { *b = m->spare[best]; m->spare[best] = m->spare[--m->spares]; return 0; }
    b->bytes = bytes; b->p = 0;
    int r = cuMemAlloc(&b->p, bytes);
    if (r == CU_OUT_OF_MEMORY && m->spares) { blocks_free_spare(m); if (S.error) return S.error; r = cuMemAlloc(&b->p, bytes); }
    if (r) b->p = 0;
    return r == CU_OUT_OF_MEMORY ? r : note(r, "cuMemAlloc(");
}
static void block_put(Blocks *m, Block *b) {
    if (!b->p) return;
    if (m->spares < COUNT(m->spare)) m->spare[m->spares++] = *b; else note(cuMemFree(b->p), "cuMemFree(");
    b->p = 0;
}
static void blocks_free(Blocks *m) {
    for (int i = 0; i < 256; i++) block_put(m, &m->map[i]);
    blocks_free_spare(m);
}

/* ---- weights: once per network ---- */
static int upload(u64 *at, const float *v, size_t n) {
    CUdeviceptr p = 0;
    CU(cuMemAlloc(&p, n * 4));
    *at = p;
    CU(cuMemcpyHtoD(p, v, n * 4));
    return 0;
}
/* the weights of a 3 x 3 x 3 convolution as k_wino_mul wants them: [36][group][ci][3 planes][CUDA_COPAD3] */
static float *wino_weights(const Op *o, size_t *n) {
    static const double M[6][3] = { {.25,0,0}, {-1./6,-1./6,-1./6}, {-1./6,1./6,-1./6}, {1./24,1./12,1./6}, {1./24,-1./12,1./6}, {0,0,1} };
    size_t G = CUDA_COPAD3, ci = (size_t)o->ci, co = (size_t)o->co, groups = (co + G - 1) / G;
    float *v = NEW(float, *n = 36 * groups * ci * 3 * G);
    for (size_t c = 0; c < co; c++) for (size_t i = 0; i < ci; i++) for (size_t z = 0; z < 3; z++) for (size_t f = 0; f < 36; f++) {
        double u = 0;
        for (size_t y = 0; y < 3; y++) for (size_t x = 0; x < 3; x++) u += M[f / 6][y] * M[f % 6][x] * o->w[(((z * 3 + y) * 3 + x) * ci + i) * co + c];
        v[(((f * groups + c / G) * ci + i) * 3 + z) * G + c % G] = (float)u;
    }
    return v;
}
static int upload_weights(Net *net) {
    if ((uintptr_t)net->gpu == S.session) return 0;
    for (int i = 0; i < net->n; i++) net->v[i].gpu[0] = net->v[i].gpu[1] = 0;
    net->gpu = (void *)S.session;                           /* from here on cuda_net_free has something to free */
    for (int i = 0; i < net->n; i++) {
        Op *o = &net->v[i];
        size_t ci = (size_t)o->ci, co = (size_t)o->co, cop = (co + CUDA_COPAD - 1) / CUDA_COPAD * CUDA_COPAD, rows = (size_t)(o->k * o->k) * ci;
        int r = 0;
        if (o->kind == OP_AFFINE) { r = upload(&o->gpu[0], o->w, ci); if (!r) r = upload(&o->gpu[1], o->b, ci); }
        else if (o->kind == OP_LINEAR) { r = upload(&o->gpu[0], o->w, co * ci); if (!r) r = upload(&o->gpu[1], o->b, co); }
        else if (o->kind == OP_CONV && cop == co) { r = upload(&o->gpu[0], o->w, rows * co); if (!r) r = upload(&o->gpu[1], o->b, co); }
        else if (o->kind == OP_CONV3) { float *v = wino_weights(o, &rows); r = upload(&o->gpu[0], v, rows); mem_free(v); if (!r) r = upload(&o->gpu[1], o->b, co); }
        else if (o->kind == OP_SUM3) { r = upload(&o->gpu[0], o->w, ci); if (!r) r = upload(&o->gpu[1], o->b, 1); }
        else if (o->kind == OP_CONV) {                      /* every row of output channels is filled up with zeros (see k_conv) */
            float part[4096];
            size_t fit = sizeof part / 4 / cop;
            if (!fit) { snprintf(S.problem, sizeof S.problem, "network %s: a convolution with %d output channels is not supported on the card", net->name, o->co); return -1; }
            CUdeviceptr p = 0;
            CU(cuMemAlloc(&p, rows * cop * 4));
            o->gpu[0] = p;
            for (size_t first = 0; first < rows; first += fit) {
                size_t m = MIN(fit, rows - first);
                memset(part, 0, m * cop * 4);
                for (size_t j = 0; j < m; j++) memcpy(part + j * cop, o->w + (first + j) * co, co * 4);
                CU(cuMemcpyHtoD(p + first * cop * 4, part, m * cop * 4));
            }
            r = upload(&o->gpu[1], o->b, co);
        }
        if (r) return r;
    }
    return 0;
}
void cuda_net_free(Net *net) {
    if (!net || !net->gpu) return;
    lock();
    if (S.ready && (uintptr_t)net->gpu == S.session && cuCtxPushCurrent(S.ctx) == 0) {
        CUcontext was;
        for (int i = 0; i < net->n; i++) for (int j = 0; j < 2; j++) if (net->v[i].gpu[j]) cuMemFree((CUdeviceptr)net->v[i].gpu[j]);
        cuCtxPopCurrent(&was);
    }
    for (int i = 0; i < net->n; i++) net->v[i].gpu[0] = net->v[i].gpu[1] = 0;
    net->gpu = NULL;
    unlock();
}

/* ================================================================================================= running a network */
typedef struct { int h[256], w[256], last[256]; size_t peak, extra; bool large; } Plan;      /* extra: once, however many images */

/* a 3 x 3 x 3 convolution of h x w (h = planes x rows): tiles, and the values in each of the two maps in between */
static void wino_size(const Op *o, int h, int w, i64 *tiles, i64 *in, i64 *out) {
    *tiles = ((i64)((w + 3) / 4) * ((h / o->planes + 3) / 4) + CUDA_TILES - 1) / CUDA_TILES * CUDA_TILES;
    *in = 36 * *tiles * o->planes * o->ci;
    *out = 36 * *tiles * o->planes * ((o->co + CUDA_COPAD3 - 1) / CUDA_COPAD3 * CUDA_COPAD3);
}
/* number of threads one image needs for an operation with output size H x W */
static i64 threads_for(const Op *o, int H, int W) {
    switch (o->kind) {
    case OP_CONV: return (i64)((H + 1) / 2) * ((W + 1) / 2) * ((o->co + CUDA_COPAD - 1) / CUDA_COPAD * CUDA_COPAD / CONV[conv_variant].group);
    case OP_CONV3: { i64 t, a, b; wino_size(o, H, W, &t, &a, &b); return MAX(a / 36, b / 36 * 3); }           /* k_wino_mul: 36 tiles x planes / 4 x groups of 12 */
    case OP_SUM3: return (i64)H * W;
    case OP_MEAN: return o->ci;
    case OP_LINEAR: return o->co;
    default: return (i64)H * W * o->co;
    }
}
static bool in_place(const Op *o, int i, const int *last) {    /* element-wise operations overwrite an input nobody needs any more */
    return (o->kind == OP_AFFINE || o->kind == OP_ADD || o->kind == OP_ADD_VECTOR) && last[o->in] == i;
}
/* sizes of all maps, and the bytes one image needs on the card at the worst moment */
static void plan(const Net *net, int h, int w, Plan *p) {
    size_t size[256] = {0}, now_bytes;
    nn_last_use(net, p->last);
    p->h[0] = h; p->w[0] = w; p->large = false; p->extra = 0;
    now_bytes = p->peak = size[0] = (size_t)h * (size_t)w * (size_t)net->channels[0] * 4;
    for (int i = 0; i < net->n; i++) {
        const Op *o = &net->v[i];
        nn_out_size(o, p->h[o->in], p->w[o->in], &p->h[o->out], &p->w[o->out]);
        int H = p->h[o->out], W = p->w[o->out];
        if (H < 1 || W < 1 || o->ci < 1 || o->co < 1 || threads_for(o, H, W) > 0x7fffff00 || (i64)p->h[o->in] * p->w[o->in] * MAX(o->ci, o->co) > 0x7fffff00) p->large = true;
        size[o->out] = (size_t)H * (size_t)W * (size_t)o->co * 4;
        if (o->kind == OP_CONV3) { i64 t, a, b; wino_size(o, H, W, &t, &a, &b); p->extra = MAX(p->extra, (size_t)(a + b) * 4); }
        if (in_place(o, i, p->last)) size[o->in] = 0; else now_bytes += size[o->out];
        p->peak = MAX(p->peak, now_bytes + (o->kind == OP_MEAN ? size[o->out] : 0));
        if (p->last[o->in] == i) { now_bytes -= size[o->in]; size[o->in] = 0; }
        if (o->in2 >= 0 && p->last[o->in2] == i) { now_bytes -= size[o->in2]; size[o->in2] = 0; }
    }
}

typedef struct { u64 p[CUDA_POINTERS]; i32 v[CUDA_NUMBERS]; } Args;
enum { A_H, A_W, A_OH, A_OW, A_CI, A_CO, A_K, A_STRIDE, A_FLAGS, A_IMAGE, A_FIRST };
/* runs a kernel for `count` threads from thread `first` on, for `images` images */
static int launch(int kernel, Args *a, i64 first, i64 count, int images) {
    void *params[CUDA_POINTERS + CUDA_NUMBERS];
    for (int i = 0; i < CUDA_POINTERS; i++) params[i] = &a->p[i];
    for (int i = 0; i < CUDA_NUMBERS; i++) params[CUDA_POINTERS + i] = &a->v[i];
    a->v[A_FIRST] = (i32)first;
    CU(cuLaunchKernel(S.fn[kernel], (unsigned)((count + CUDA_BLOCK - 1) / CUDA_BLOCK), (unsigned)images, 1, CUDA_BLOCK, 1, 1, 0, NULL, params, NULL));
    return 0;
}
static int run_op(const Op *o, Blocks *m, const Plan *p, int images, Block out) {
    static const int kernels[] = { [OP_AFFINE] = CUDA_k_affine, [OP_CONV] = CUDA_k_conv, [OP_ADD] = CUDA_k_add, [OP_CONCAT] = CUDA_k_concat, [OP_MAXPOOL] = CUDA_k_maxpool,
        [OP_UP2] = CUDA_k_up2, [OP_BILINEAR2] = CUDA_k_bilinear2, [OP_MEAN] = CUDA_k_mean, [OP_LINEAR] = CUDA_k_linear, [OP_ADD_VECTOR] = CUDA_k_add_vector,
        [OP_CONV3] = CUDA_k_wino_mul, [OP_POOL3] = CUDA_k_pool3, [OP_JOIN3] = CUDA_k_join3, [OP_SUM3] = CUDA_k_sum3 };
    int H = p->h[o->out], W = p->w[o->out];
    Args a = { { m->map[o->in].p, o->in2 >= 0 ? m->map[o->in2].p : 0, out.p, o->gpu[0], o->gpu[1] },
               { p->h[o->in], p->w[o->in], H, W, o->ci, o->co, o->k, o->stride, (o->relu ? CUDA_RELU : 0) | (o->mirror ? CUDA_MIRROR : 0), 0, 0 } };
    i64 threads = threads_for(o, H, W);
    if (o->kind >= OP_CONV3) a.v[A_STRIDE] = o->planes;
    if (o->kind == OP_JOIN3) a.v[A_K] = o->cut[0] << 16 | o->cut[1];
    if ((unsigned)o->kind >= (unsigned)COUNT(kernels)) return note(-1, "unknown operation(");
    if (o->kind == OP_CONV3) {                              /* one image at a time: three kernels, two maps in between */
        i64 tiles, in, half;
        wino_size(o, H, W, &tiles, &in, &half);
        Block t1 = {0}, t2 = {0};
        int r = block_get(m, (size_t)in * 4, &t1);
        if (!r) r = block_get(m, (size_t)half * 4, &t2);
        i64 mul = 36 * tiles * ((o->planes + 3) / 4) * ((o->co + CUDA_COPAD3 - 1) / CUDA_COPAD3);
        i64 step = MAX(((i64)1 << 32) / ((i64)12 * CUDA_COPAD3 * o->ci) / CUDA_BLOCK, 1) * CUDA_BLOCK;       /* threads of one launch (see WORK_MOST) */
        for (int j = 0; j < images && !r; j++) {
            a.v[A_IMAGE] = j;
            a.p[0] = m->map[o->in].p; a.p[2] = t1.p;
            r = launch(CUDA_k_wino_in, &a, 0, in / 36, 1);
            a.p[0] = t1.p; a.p[2] = t2.p;
            for (i64 first = 0; first < mul && !r; first += step) r = launch(CUDA_k_wino_mul, &a, first, MIN(step, mul - first), 1);
            a.p[0] = t2.p; a.p[2] = out.p;
            if (!r) r = launch(CUDA_k_wino_out, &a, 0, tiles * o->planes * o->co, 1);
        }
        if (!r) r = note(cuCtxSynchronize(), "cuCtxSynchronize(");
        block_put(m, &t1); block_put(m, &t2);
        return r;
    }
    if (o->kind == OP_CONV) {                               /* in pieces that do not take long: several images, or part of one */
        conv_work += (double)images * H * W * o->co * o->k * o->k * o->ci;
        int kernel = CONV[conv_variant].kernel;
        i64 each = (i64)4 * CONV[conv_variant].group * o->k * o->k * o->ci, step = MAX(((i64)1 << work_log2) / each / CUDA_BLOCK, 1) * CUDA_BLOCK;
        int together = (int)MIN(step / MAX(threads, 1), 65535);
        launches_done = launches_full = 0;
#define LAUNCH(first, count, m, full) do { \
            double tic_ = op_seconds ? now() : 0; \
            int r_ = launch(kernel, &a, first, count, m); \
            if (r_) return r_; \
            launches_done++; launches_full += (full); \
            if (op_seconds) { CU(cuCtxSynchronize()); launch_longest = MAX(launch_longest, now() - tic_); } \
        } while (0)
        for (int j = 0; j < images; ) {
            a.v[A_IMAGE] = j;
            if (together >= 1) {
                int m = MIN(together, images - j);
                LAUNCH(0, threads, m, m == together);
                j += m;
                continue;
            }
            for (i64 first = 0; first < threads; first += step) LAUNCH(first, MIN(step, threads - first), 1, threads - first >= step);
            j++;
        }
#undef LAUNCH
        return 0;
    }
    if (o->kind == OP_MEAN && o->relu) {                    /* the averages, then scaled to length 1 */
        Block mean;
        int r = block_get(m, out.bytes, &mean);
        if (r) return r;
        a.p[2] = mean.p;
        r = launch(CUDA_k_mean, &a, 0, threads, images);
        a.p[0] = mean.p; a.p[2] = out.p;
        if (!r) r = launch(CUDA_k_unit, &a, 0, threads, images);
        if (!r) r = note(cuCtxSynchronize(), "cuCtxSynchronize(");
        block_put(m, &mean);
        return r;
    }
    return launch(kernels[o->kind], &a, 0, threads, images);
}
enum { STOPPED = -2 };
/* `images` images of the batch, from image `first` on. 0, a CUDA error (2 = the card is full) or STOPPED. */
static int run_images(Net *net, const float *input, int first, int images, const Plan *p, Blocks *m, Map *out) {
    size_t n = (size_t)images, bytes = n * (size_t)p->h[0] * (size_t)p->w[0] * (size_t)net->channels[0] * 4;
    int r = block_get(m, bytes, &m->map[0]);
    if (r) return r;
    double start = now();
    CU(cuMemcpyHtoD(m->map[0].p, input + (size_t)first * (bytes / n / 4), bytes));
    for (int i = 0; i < net->n; i++) {
        const Op *o = &net->v[i];
        if (cancel_requested) return STOPPED;
        bool same = in_place(o, i, p->last);
        Block b = m->map[o->in];
        double t0 = now();
        if (i == 0 && cuda_clock) cuda_clock[0] += t0 - start;
        if (!same && (r = block_get(m, n * (size_t)p->h[o->out] * (size_t)p->w[o->out] * (size_t)o->co * 4, &b)) != 0) return r;
        double tic = now();
        launches_done = launches_full = 0;
        r = run_op(o, m, p, images, b);
        if (same) m->map[o->in].p = 0;
        m->map[o->out] = b;
        if (r) return r;
        CU(cuCtxSynchronize());                             /* an error of the card shows here; also nothing is freed while in use */
        if (op_seconds) op_seconds[i] += now() - tic;
        if (cuda_clock) cuda_clock[2 + i] += now() - t0;
        if (o->kind == OP_CONV && !work_fixed && launches_full > 0) {      /* launches of this size: too long, or room for more? */
            double each = (now() - tic) / launches_done;
            if (each > .3 && work_log2 > WORK_LEAST) work_log2--;
            else if (each < .1 && launches_full == launches_done && work_log2 < WORK_MOST) work_log2++;
        }
        if (p->last[o->in] == i) block_put(m, &m->map[o->in]);
        if (o->in2 >= 0 && p->last[o->in2] == i) block_put(m, &m->map[o->in2]);
    }
    start = now();
    for (int i = 0; i < net->n_out; i++) {
        size_t size = (size_t)out[i].h * (size_t)out[i].w * (size_t)out[i].c * 4;
        CU(cuMemcpyDtoH((char *)out[i].v + (size_t)first * size, m->map[net->outputs[i]].p, n * size));
    }
    if (cuda_clock) cuda_clock[1] += now() - start;
    for (int i = 0; i < net->maps; i++) block_put(m, &m->map[i]);
    return S.error;
}
static Blocks blocks;                                       /* used with the lock held */
static bool keep;
static size_t kept_needs;                                   /* the most that a run needed whose memory was kept */
/* true: the memory on the card is kept from one cuda_run to the next, for many runs in a row; false: given back */
void cuda_keep(bool on) {
    lock();
    keep = on;
    if (!on) kept_needs = 0;
    if (!on && S.ready && blocks.spares) {
        CUcontext was;
        if (cuCtxPushCurrent(S.ctx) == 0) { blocks_free(&blocks); cuCtxPopCurrent(&was); }
    }
    unlock();
}
bool cuda_run(Net *net, const float *input, int n, int h, int w, Map *out) { return cuda_run_to(net, input, n, h, w, out, NULL); }
bool cuda_run_to(Net *net, const float *input, int n, int h, int w, Map *out, float *space) {
    Plan p;
    if (!S.ready || n < 1 || h < 1 || w < 1 || net->n < 1 || net->n_out < 1) return false;
    plan(net, h, w, &p);
    if (p.large) return false;
    for (int i = 0; i < net->n_out; i++) out[i].v = NULL;
    for (int i = 0; i < net->n_out; i++) {                  /* before the card is touched: this may fail */
        int m = net->outputs[i];
        out[i] = (Map){ i == 0 && space ? space : NEW_RAW(float, (size_t)n * (size_t)p.h[m] * (size_t)p.w[m] * (size_t)net->channels[m]), n, p.h[m], p.w[m], net->channels[m] };
    }
    lock();
    int r = -1;
    bool fatal = false, pushed = false;
    size_t free_bytes = 0, total = 0;
    CUcontext was;
    S.error = 0; S.where[0] = 0;
    if (!S.ready) goto done;                                /* switched off while this thread waited */
    fatal = true;
    S.problem[0] = 0;
    if (note(cuCtxPushCurrent(S.ctx), "cuCtxPushCurrent(")) goto done;
    pushed = true;
    if (upload_weights(net)) goto done;
    /* asking for the free memory can be slow; not needed when the run before was as large and its memory was kept */
    size_t needs = (size_t)n * p.peak + p.extra;
    bool known = keep && blocks.spares && needs <= kept_needs;
    if (!known && note(cuMemGetInfo(&free_bytes, &total), "cuMemGetInfo(")) goto done;
    for (int i = 0; i < blocks.spares; i++) free_bytes += blocks.spare[i].bytes;
    i64 fit = known ? n : (i64)(((double)free_bytes * .9 - (double)p.extra) / (double)p.peak);
    if (fit < 1) {                                          /* not an error of the card: the next, smaller image may fit */
        if (!S.told_large) log_line("network %s: one %d x %d image needs %.0f MB on the graphics card and %.0f MB are free: the processor does this one", net->name, w, h, (double)p.peak / 1e6, (double)free_bytes / 1e6);
        S.told_large = true; fatal = false;
        goto done;
    }
    int step = (int)MIN(MIN(fit, n), 65535);
    for (int first = 0; first < n; ) {
        int m = MIN(step, n - first);
        r = run_images(net, input, first, m, &p, &blocks, out);
        if (r == CU_OUT_OF_MEMORY && m > 1 && !S.error) { blocks_free(&blocks); step = m / 2; continue; }      /* fewer images at a time */
        if (r) break;
        first += m;
    }
    if (r == CU_OUT_OF_MEMORY) note(r, "cuMemAlloc(");
    if (r == STOPPED) fatal = false;
    if (r || !keep) blocks_free(&blocks);
    kept_needs = r || !keep ? 0 : MAX(kept_needs, step >= n ? needs : 0);
    if (!r && S.error) r = S.error;                         /* giving memory back failed */
    if (!r) fatal = false;
done:
    if (pushed && note(cuCtxPopCurrent(&was), "cuCtxPopCurrent(")) { fatal = true; r = S.error; }
    if (fatal) {
        if (!S.problem[0]) { char doing[160]; snprintf(doing, sizeof doing, "network %s", net->name); describe_error(doing); }
        switch_off();
    }
    unlock();
    if (r) for (int i = 0; i < net->n_out; i++) { if (i > 0 || !space) mem_free(out[i].v); out[i].v = NULL; }
    if (r == STOPPED) fail("stopped");
    return r == 0;
}

/* ================================================================================================= spot filters */
/* The background filter (kind 1) or the LoG filter (kind 2) of spots.c on the card, in strips of rows as there, with
   the kernels k_s_... The result is that of the processor, bit for bit (spots.c checks that once on a small stack).
   false: nothing useful is in f->out and the processor must do the work (the card is full, or was switched off). */
static int filter_strips(const CudaFilter *f, int rows_most) {
    int d = f->d, h = f->h, w = f->w, reach = 0, r = 0;
    for (int o = 0; o < 2; o++) if (f->use[1] && f->k[1][o]) reach = MAX(reach, f->r[1][o]);
    u64 wt[3][2] = {{0}};
    CUdeviceptr buf[7] = {0};                               /* pixels in, pixels out, a, zf, tmp, sum, v */
    for (int a = 0; a < 3 && !r; a++) for (int o = 0; o < 2 && !r; o++)
        if (f->use[a] && f->k[a][o]) {
            CUdeviceptr p = 0;
            size_t bytes = (size_t)(2 * f->r[a][o] + 1) * 8;
            r = note(cuMemAlloc(&p, bytes), "cuMemAlloc(");
            wt[a][o] = p;
            if (!r) r = note(cuMemcpyHtoD(p, f->k[a][o] - f->r[a][o], bytes), "cuMemcpyHtoD(");
        }
    CUdeviceptr one = 0;
    const double unit = 1;
    if (!r) r = note(cuMemAlloc(&one, 8), "cuMemAlloc(");
    if (!r) r = note(cuMemcpyHtoD(one, &unit, 8), "cuMemcpyHtoD(");
    size_t free_bytes = 0, total = 0;
    if (!r) r = note(cuMemGetInfo(&free_bytes, &total), "cuMemGetInfo(");
    /* rows per strip: as many as fit in half of the free memory, at most rows_most */
    int rows = MIN(h, rows_most);
    size_t per_row = (size_t)d * (size_t)w;
#define NEED(rows) (per_row * ((size_t)((rows) + 2 * reach) * (2 + 16) + (size_t)(rows) * (2 + 24)))
    while (!r && rows > 8 && NEED(rows) > free_bytes / 2) rows /= 2;
    if (!r && NEED(rows) > free_bytes / 2) r = CU_OUT_OF_MEMORY;
#undef NEED
    if (!r) {
        size_t in_n = per_row * (size_t)(MIN(h, rows + 2 * reach)), n = per_row * (size_t)rows;
        size_t bytes[7] = { in_n * 2, n * 2, in_n * 8, in_n * 8, n * 8, n * 8, n * 8 };
        for (int i = 0; i < 7 && !r; i++) { r = cuMemAlloc(&buf[i], bytes[i]); if (r != CU_OUT_OF_MEMORY) note(r, "cuMemAlloc("); }
    }
    for (int y0 = 0; y0 < h && !r; y0 += rows) {
        if (cancel_requested) { r = STOPPED; break; }
        int y1 = MIN(h, y0 + rows), lo = MAX(0, y0 - reach), hi = MIN(h, y1 + reach), in_rows = hi - lo, out_rows = y1 - y0;
        size_t in_plane = (size_t)in_rows * (size_t)w, plane = (size_t)out_rows * (size_t)w;
        for (int z = 0; z < d && !r; z++)
            r = note(cuMemcpyHtoD(buf[0] + (size_t)z * in_plane * 2, f->in + ((size_t)z * (size_t)h + (size_t)lo) * (size_t)w, in_plane * 2), "cuMemcpyHtoD(");
        if (r) break;
        Args a = { { buf[0], 0, buf[2], 0, 0 }, { in_rows, w, in_rows, 0, 0, 0, 0, 0, 0, 0, 0 } };
        r = launch(CUDA_k_s_double, &a, 0, (i64)in_plane, d);
        /* one pass along an axis; from: rows of the input buffer (in_rows or out_rows), to: rows of the output */
#define PASS(axis, order, src, src_rows, dst, dst_rows, off, first_row) do { \
            Args q = { { src, 0, dst, wt[axis][order], 0 }, \
                       { src_rows, w, dst_rows, axis == 0 ? d : axis == 1 ? h : w, axis, f->nearest, f->r[axis][order], off, first_row, 0, 0 } }; \
            if (!r) r = launch(CUDA_k_s_pass, &q, 0, (i64)(dst_rows) * w, d); \
        } while (0)
        /* as strip_yx of spots.c: src holds in_rows rows; the result in dst (out_rows rows); returns nothing */
#define YX(src, order_y, order_x, dst) do { \
            CUdeviceptr s_ = src; int rows_ = in_rows, off_ = y0 - lo; \
            if (f->use[1]) { PASS(1, order_y, s_, rows_, buf[4], out_rows, off_, lo); s_ = buf[4]; rows_ = out_rows; off_ = 0; } \
            if (f->use[2]) PASS(2, order_x, s_, rows_, dst, out_rows, off_, 0); \
            else { Args q = { { s_, 0, dst, one, 0 }, { rows_, w, out_rows, w, 2, 0, 0, off_, 0, 0, 0 } };          /* a copy: times 1 */ \
                   if (!r) r = launch(CUDA_k_s_pass, &q, 0, (i64)out_rows * w, d); } \
        } while (0)
        CUdeviceptr z0 = buf[2];
        if (f->kind == 2) {
            CUdeviceptr z2 = buf[2];
            if (f->use[0]) { PASS(0, 1, buf[2], in_rows, buf[3], in_rows, 0, 0); z2 = buf[3]; }
            YX(z2, 0, 0, buf[5]);
            if (f->use[0]) { PASS(0, 0, buf[2], in_rows, buf[3], in_rows, 0, 0); z0 = buf[3]; }
            YX(z0, 1, 0, buf[6]);
            Args add = { { buf[5], buf[6], buf[5], 0, 0 }, { out_rows, w, out_rows, 0, 0, 0, 0, 0, 0, 0, 0 } };
            if (!r) r = launch(CUDA_k_s_add, &add, 0, (i64)plane, d);
            YX(z0, 0, 1, buf[6]);
            if (!r) r = launch(CUDA_k_s_add, &add, 0, (i64)plane, d);
            Args last = { { buf[5], 0, buf[1], 0, 0 }, { out_rows, w, out_rows, 0, 0, 0, 0, 0, 0, 0, 0 } };
            if (!r && !f->raw) r = launch(CUDA_k_s_log, &last, 0, (i64)plane, d);
        } else {
            if (f->use[0]) { PASS(0, 0, buf[2], in_rows, buf[3], in_rows, 0, 0); z0 = buf[3]; }
            YX(z0, 0, 0, buf[5]);
            Args last = { { buf[5], buf[0], buf[1], 0, 0 }, { in_rows, w, out_rows, 0, 0, 0, 0, y0 - lo, 0, 0, 0 } };
            if (!r && !f->raw) r = launch(CUDA_k_s_background, &last, 0, (i64)plane, d);
        }
#undef YX
#undef PASS
        for (int z = 0; z < d && !r; z++) {
            size_t to = ((size_t)z * (size_t)h + (size_t)y0) * (size_t)w;
            if (f->raw) r = note(cuMemcpyDtoH(f->raw + to, buf[5] + (size_t)z * plane * 8, plane * 8), "cuMemcpyDtoH(");
            else r = note(cuMemcpyDtoH(f->out + to, buf[1] + (size_t)z * plane * 2, plane * 2), "cuMemcpyDtoH(");
        }
    }
    if (r > 0 && r != CU_OUT_OF_MEMORY) note(cuCtxSynchronize(), "cuCtxSynchronize(");
    for (int i = 0; i < 7; i++) if (buf[i]) note(cuMemFree(buf[i]), "cuMemFree(");
    if (one) note(cuMemFree(one), "cuMemFree(");
    for (int a = 0; a < 3; a++) for (int o = 0; o < 2; o++) if (wt[a][o]) note(cuMemFree(wt[a][o]), "cuMemFree(");
    return r ? r : S.error;
}
bool cuda_filter(const CudaFilter *f, int rows_most) {
    if (!S.ready || f->d < 1 || f->h < 1 || f->w < 1 || f->d > 65535 || (i64)f->h * f->w > 0x7fffff00) return false;
    lock();
    int r = -1;
    bool fatal = false, pushed = false;
    CUcontext was;
    S.error = 0; S.where[0] = 0;
    if (!S.ready) goto done;
    fatal = true;
    S.problem[0] = 0;
    if (note(cuCtxPushCurrent(S.ctx), "cuCtxPushCurrent(")) goto done;
    pushed = true;
    r = filter_strips(f, rows_most > 0 ? rows_most : 256);
    if (r == CU_OUT_OF_MEMORY && !S.error) {
        if (!S.told_large) log_line("the graphics card has too little free memory for the spot filters: the processor does them");
        S.told_large = true;
    }
    if (!r || r == STOPPED || (r == CU_OUT_OF_MEMORY && !S.error)) fatal = false;
done:
    if (pushed && note(cuCtxPopCurrent(&was), "cuCtxPopCurrent(")) { fatal = true; r = S.error; }
    if (fatal) {
        if (!S.problem[0]) describe_error("spot filter");
        switch_off();
    }
    unlock();
    if (r == STOPPED) fail("stopped");
    return r == 0;
}

/* The local maxima of spots.c on the card: 1 where a pixel is the largest within reach[z, y, x] pixels, edges mirrored.
   Whole numbers only, so the result is that of the processor. false: the processor must do it. */
static int maxima_strips(const unsigned short *in, unsigned char *out, int d, int h, int w, const int reach[3], int rows_most) {
    int r = 0, ry = reach[1];
    CUdeviceptr buf[4] = {0};                               /* pixels in, after z, after y, the result */
    size_t free_bytes = 0, total = 0, per_row = (size_t)d * (size_t)w;
    r = note(cuMemGetInfo(&free_bytes, &total), "cuMemGetInfo(");
    int rows = MIN(h, rows_most);
#define NEED(rows) (per_row * ((size_t)((rows) + 2 * ry) * 4 + (size_t)(rows) * 3))
    while (!r && rows > 8 && NEED(rows) > free_bytes / 2) rows /= 2;
    if (!r && NEED(rows) > free_bytes / 2) r = CU_OUT_OF_MEMORY;
#undef NEED
    if (!r) {
        size_t in_n = per_row * (size_t)(MIN(h, rows + 2 * ry)), n = per_row * (size_t)rows;
        size_t bytes[4] = { in_n * 2, in_n * 2, n * 2, n };
        for (int i = 0; i < 4 && !r; i++) { r = cuMemAlloc(&buf[i], bytes[i]); if (r != CU_OUT_OF_MEMORY) note(r, "cuMemAlloc("); }
    }
    for (int y0 = 0; y0 < h && !r; y0 += rows) {
        if (cancel_requested) { r = STOPPED; break; }
        int y1 = MIN(h, y0 + rows), lo = MAX(0, y0 - ry), hi = MIN(h, y1 + ry), in_rows = hi - lo, out_rows = y1 - y0;
        size_t in_plane = (size_t)in_rows * (size_t)w, plane = (size_t)out_rows * (size_t)w;
        for (int z = 0; z < d && !r; z++)
            r = note(cuMemcpyHtoD(buf[0] + (size_t)z * in_plane * 2, in + ((size_t)z * (size_t)h + (size_t)lo) * (size_t)w, in_plane * 2), "cuMemcpyHtoD(");
        Args az = { { buf[0], 0, buf[1], 0, 0 }, { in_rows, w, in_rows, d, 0, 0, reach[0], 0, 0, 0, 0 } };
        if (!r) r = launch(CUDA_k_s_max, &az, 0, (i64)in_plane, d);
        Args ay = { { buf[1], 0, buf[2], 0, 0 }, { in_rows, w, out_rows, h, 1, 0, ry, y0 - lo, lo, 0, 0 } };
        if (!r) r = launch(CUDA_k_s_max, &ay, 0, (i64)plane, d);
        Args ax = { { buf[2], buf[0], buf[3], 0, 0 }, { in_rows, w, out_rows, w, 2, 0, reach[2], y0 - lo, 0, 0, 0 } };
        if (!r) r = launch(CUDA_k_s_peak, &ax, 0, (i64)plane, d);
        for (int z = 0; z < d && !r; z++)
            r = note(cuMemcpyDtoH(out + ((size_t)z * (size_t)h + (size_t)y0) * (size_t)w, buf[3] + (size_t)z * plane, plane), "cuMemcpyDtoH(");
    }
    if (r > 0 && r != CU_OUT_OF_MEMORY) note(cuCtxSynchronize(), "cuCtxSynchronize(");
    for (int i = 0; i < 4; i++) if (buf[i]) note(cuMemFree(buf[i]), "cuMemFree(");
    return r ? r : S.error;
}
bool cuda_maxima(const unsigned short *in, unsigned char *out, int d, int h, int w, const int reach[3], int rows_most) {
    if (!S.ready || d < 1 || h < 1 || w < 1 || d > 65535 || (i64)h * w > 0x7fffff00) return false;
    lock();
    int r = -1;
    bool fatal = false, pushed = false;
    CUcontext was;
    S.error = 0; S.where[0] = 0;
    if (!S.ready) goto done;
    fatal = true;
    S.problem[0] = 0;
    if (note(cuCtxPushCurrent(S.ctx), "cuCtxPushCurrent(")) goto done;
    pushed = true;
    r = maxima_strips(in, out, d, h, w, reach, rows_most > 0 ? rows_most : 512);
    if (!r || r == STOPPED || (r == CU_OUT_OF_MEMORY && !S.error)) fatal = false;
done:
    if (pushed && note(cuCtxPopCurrent(&was), "cuCtxPopCurrent(")) { fatal = true; r = S.error; }
    if (fatal) {
        if (!S.problem[0]) describe_error("local maxima");
        switch_off();
    }
    unlock();
    if (r == STOPPED) fail("stopped");
    return r == 0;
}

/* ================================================================================================= measuring */
int cuda_conv_variants(void) { return COUNT(CONV); }
const char *cuda_conv_name(int v) { return CONV[v].name; }
/* For buddy --gpu-timing: the kernel and the size of a launch for the runs that follow (variant < 0: as it was;
   launch_log2 0: as it was, < 0: adapting again), and where the time per operation is added up (NULL: not measured;
   measuring waits after every launch, which costs a little). Returns the longest single launch since the last call,
   in seconds. Not while networks are running. */
double cuda_measure(int variant, int launch_log2, double *seconds_per_op) {
    lock();
    double longest = launch_longest;
    if (variant >= 0 && variant < COUNT(CONV)) conv_variant = variant;
    if (launch_log2 >= WORK_LEAST && launch_log2 <= 36) { work_log2 = launch_log2; work_fixed = true; }
    else if (launch_log2 < 0) { work_log2 = WORK_START; work_fixed = false; }
    op_seconds = seconds_per_op;
    launch_longest = 0;
    unlock();
    return longest;
}

/* ================================================================================================= test at the start */
/* A small network with every kind of operation and awkward sizes, on the card and on the processor. A card or driver
   that computes something else is not used. */
static u32 test_seed;
static float test_random(void) { test_seed = test_seed * 1664525u + 1013904223u; return (float)(test_seed >> 8) / 16777216.f - .5f; }
static float *test_values(size_t n, float scale) { float *v = NEW_RAW(float, n); for (size_t i = 0; i < n; i++) v[i] = test_random() * scale; return v; }
static int test_op(Net *n, OpKind kind, int in, int in2, int co, int k, int stride, bool mirror, bool relu) {
    Op o = { .kind = kind, .in = in, .in2 = in2, .ci = n->channels[in], .co = co, .k = k, .stride = stride, .mirror = mirror, .relu = relu };
    o.out = n->maps;
    n->channels[n->maps++] = co;
    if (kind == OP_AFFINE) { o.w = test_values((size_t)co, 2); o.b = test_values((size_t)co, 1); }
    if (kind == OP_CONV) { o.w = test_values((size_t)(k * k * o.ci * co), 4.f / (float)(k * k * o.ci)); o.b = test_values((size_t)co, 1); }
    if (kind == OP_CONV3) { o.w = test_values((size_t)(27 * o.ci * co), 4.f / (float)(27 * o.ci)); o.b = test_values((size_t)co, 1); }
    if (kind == OP_SUM3) { o.w = test_values((size_t)o.ci, 1); o.b = test_values(1, 1); }
    if (kind == OP_LINEAR) { o.w = test_values((size_t)(o.ci * co), 1); o.b = test_values((size_t)co, 1); }
    PUSH(*n, o);
    return o.out;
}
static Net *test_images(void) {                             /* for images of 11 x 14 */
    Net *t = NEW(Net, 1);
    t->name = (char *)"test";
    t->channels[t->maps++] = 3;
    int m1 = test_op(t, OP_AFFINE, 0, -1, 3, 1, 1, false, true);
    int m2 = test_op(t, OP_CONV, m1, -1, 13, 3, 1, true, false);            /* 11 x 14 */
    int m3 = test_op(t, OP_CONV, m2, -1, 16, 3, 2, false, true);            /* 6 x 7 */
    int m4 = test_op(t, OP_CONV, m3, -1, 16, 1, 1, false, false);
    int m5 = test_op(t, OP_ADD, m3, m4, 16, 1, 1, false, true);
    int m6 = test_op(t, OP_MAXPOOL, m5, -1, 16, 2, 2, false, false);        /* 3 x 3 */
    int m7 = test_op(t, OP_UP2, m6, -1, 16, 1, 1, false, false);            /* 6 x 6 */
    int m8 = test_op(t, OP_MAXPOOL, m2, -1, 13, 3, 2, false, false);        /* 6 x 7 */
    int m9 = test_op(t, OP_CONCAT, m5, m8, 29, 1, 1, false, false);
    int m10 = test_op(t, OP_MEAN, m9, -1, 29, 1, 1, false, true);
    int m11 = test_op(t, OP_LINEAR, m10, -1, 16, 1, 1, false, false);
    int m12 = test_op(t, OP_ADD_VECTOR, m5, m11, 16, 1, 1, false, false);
    int m13 = test_op(t, OP_BILINEAR2, m12, -1, 16, 1, 1, false, false);    /* 12 x 14 */
    int m14 = test_op(t, OP_CONV, m13, -1, 5, 7, 2, false, true);           /* 6 x 7 */
    int m15 = test_op(t, OP_CONV, m7, -1, 3, 1, 2, true, false);            /* 3 x 3 */
    int m16 = test_op(t, OP_CONV, m9, -1, 32, 3, 1, true, true);            /* 6 x 7 */
    int m17 = test_op(t, OP_MEAN, m16, -1, 32, 1, 1, false, false);
    int m18 = test_op(t, OP_LINEAR, m17, -1, 7, 1, 1, false, false);
    t->outputs[t->n_out++] = m13; t->outputs[t->n_out++] = m14; t->outputs[t->n_out++] = m15; t->outputs[t->n_out++] = m18;
    return t;
}
static Net *test_stack(void) {                              /* for stacks of 6 x 10 x 14 */
    Net *t = NEW(Net, 1);
    t->name = (char *)"test of stacks";
    t->channels[t->maps++] = 3;
    int m1 = test_op(t, OP_CONV3, 0, -1, 13, 1, 1, false, true);            t->v[t->n - 1].planes = 6;
    int m2 = test_op(t, OP_POOL3, m1, -1, 13, 1, 1, false, false);          t->v[t->n - 1].planes = 6;      /* 3 x 5 x 7 */
    int m3 = test_op(t, OP_CONV3, m2, -1, 24, 1, 1, false, false);          t->v[t->n - 1].planes = 3;
    int m4 = test_op(t, OP_JOIN3, m3, m1, 37, 1, 1, false, false);
    Op *o = &t->v[t->n - 1];
    o->planes = 6; o->cut[0] = 1; o->cut[1] = 2; o->cut[2] = 7; o->cut[3] = 9;                              /* 6 x 7 x 9 */
    int m5 = test_op(t, OP_CONV3, m4, -1, 5, 1, 1, false, false);           t->v[t->n - 1].planes = 6;
    int m6 = test_op(t, OP_SUM3, m5, -1, 1, 1, 1, false, false);            t->v[t->n - 1].planes = 6;
    t->outputs[t->n_out++] = m5; t->outputs[t->n_out++] = m2; t->outputs[t->n_out++] = m6;
    return t;
}
static bool test_net(Net *t, int N, int H, int W) {
    Map a[4] = {{0}}, b[4] = {{0}};
    float *in = test_values((size_t)(N * H * W * 3), 2);
    double worst = 0;
    int bad = -1;
    bool ran = cuda_run(t, in, N, H, W, a);
    if (ran) {
        nn_run_cpu(t, in, N, H, W, b);
        for (int i = 0; i < t->n_out; i++) {
            size_t n = (size_t)N * (size_t)b[i].h * (size_t)b[i].w * (size_t)b[i].c;
            if (a[i].h != b[i].h || a[i].w != b[i].w || a[i].c != b[i].c) { bad = i; break; }
            double top = 0, d = 0;
            for (size_t j = 0; j < n; j++) {
                double e = (double)a[i].v[j] - b[i].v[j];
                top = MAX(top, fabs((double)b[i].v[j])); d = MAX(d, fabs(e));
                if (!(fabs(e) <= 1e9)) d = 1e30;              /* not a number */
            }
            if (!(d <= 1e-4 * (1 + top))) bad = i;
            worst = MAX(worst, d);
        }
    }
    cuda_net_free(t);
    for (int i = 0; i < 4; i++) { mem_free(a[i].v); mem_free(b[i].v); }
    for (int i = 0; i < t->n; i++) { mem_free(t->v[i].w); mem_free(t->v[i].b); mem_free(t->v[i].packed); }
    mem_free(t->v); mem_free(t); mem_free(in);
    if (!ran) return false;                                 /* already switched off and logged */
    if (bad < 0) return true;
    lock();
    if (S.ready) { snprintf(S.problem, sizeof S.problem, "%s computes other numbers than the processor (test output %d differs by %.3g)", S.name, bad, worst); switch_off(); }
    unlock();
    return false;
}
static bool self_test(void) {
    test_seed = 12345;
    return test_net(test_images(), 3, 11, 14) && test_net(test_stack(), 2, 60, 14);
}
