/* engine.c - the computations of engine.h: the pipeline steps in a thread of their own (pipeline.c does the work) and the
   stages of the spot tuning panel (spots.c). The parts of engine.h that only need files are in engine_files.c. */
#include <math.h>
#include <stdlib.h>
#include "engine.h"
#include "pipeline.h"
#include "spots.h"
#include "glint.h"
#include "cuda.h"

static struct { volatile int running; PipelineRun run; char *cfg_file, *inputdir, *outputdir; } E;

static void run_thread(void *arg) { (void)arg; pipeline_run(&E.run); }
static EngineNotify user_notify;
static void forward(const EngineEvent *e, void *user) {
    if (e->kind == ENGINE_FINISHED) E.running = 0;
    if (user_notify) user_notify(e, user);
}
void engine_start(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite, EngineNotify notify, void *user) {
    if (E.running) fail("A step is running already.");
    if (!cfg_file || !*cfg_file || !file_exists(cfg_file)) fail("Choose a config file first.");
    mem_free(E.cfg_file); mem_free(E.inputdir); mem_free(E.outputdir);
    E.cfg_file = str_dup(cfg_file);
    E.inputdir = str_dup(inputdir ? inputdir : "");
    E.outputdir = str_dup(outputdir ? outputdir : "");
    user_notify = notify;
    E.run = (PipelineRun){ E.cfg_file, E.inputdir, E.outputdir, step, overwrite, forward, user };
    if (*E.outputdir && dir_exists(E.outputdir)) log_to_file(path_join(E.outputdir, "buddy_log.txt"));
    E.running = 1;
    thread_start(run_thread, NULL);
}
void engine_stop_after_image(void) { pipeline_stop_after_image(); }
bool engine_running(void) { return E.running; }

/* ---- spot tuning ---- */
static Arr as_u16(Arr stack, bool *copied) {
    *copied = stack.type != U16;
    if (!stack.p) fail("Read an image first.");
    return *copied ? arr_to(stack, U16) : stack;
}
Arr engine_filter(Arr stack, const double sigma[3]) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    Arr out = remove_background(s, sigma);
    if (copied) arr_free(&s);
    return out;
}
/* ---- what the window may see of a detection that is going on: see EngineLook ---- */
EngineLook *engine_look_new(int h, int w, bool glint) {
    EngineLook *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    size_t n = (size_t)h * (size_t)w;
    k->h = h; k->w = w; k->refs = 1;
    k->bh = (h + LOOK_BLOCK - 1) / LOOK_BLOCK; k->bw = (w + LOOK_BLOCK - 1) / LOOK_BLOCK;
    k->pic = calloc(n + 1, 1);
    if (glint) { k->answer = calloc(n + 1, 1); k->done = calloc((size_t)k->bh * (size_t)k->bw + 1, 1); }
    if (!k->pic || (glint && (!k->answer || !k->done))) { engine_look_release(k); return NULL; }
    return k;
}
void engine_look_release(EngineLook *k) {
    if (!k || __atomic_sub_fetch(&k->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    free(k->pic); free(k->answer); free(k->done); free(k);
}
static int by_float(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
/* 0..255 from the haze (0) to the bright spots (255) */
static void look_picture(EngineLook *k, const float *v, double dark, double bright) {
    size_t n = (size_t)k->h * (size_t)k->w, m = 0, step = n / 40000 + 1;
    float *some = malloc(sizeof(float) * (n / step + 2));
    if (!some) return;
    for (size_t i = 0; i < n; i += step) some[m++] = v[i];
    qsort(some, m, sizeof *some, by_float);
    float lo = some[(size_t)((double)m * dark)], hi = some[MIN((size_t)((double)m * bright), m - 1)];
    free(some);
    if (hi <= lo) hi = lo + 1;
    for (size_t i = 0; i < n; i++) { float t = (v[i] - lo) / (hi - lo); k->pic[i] = (u8)(CLAMP(t, 0, 1) * 255); }
    __atomic_store_n(&k->pic_ready, 1, __ATOMIC_RELEASE);
}
__attribute__((optimize("O3"))) static void row_max(float *restrict a, const float *restrict b, int n) { for (int i = 0; i < n; i++) a[i] = b[i] > a[i] ? b[i] : a[i]; }

/* Glint writes the network's value of every voxel into one large array, tile by tile. The last voxel of every block is
   marked beforehand; once the mark is gone the block has its answer. */
typedef struct { EngineLook *k; Arr norm, score; int stop, ended; } GlintLook;
static const u32 MARK = 0x7fc0beef;                          /* a NaN that no calculation gives */
static u32 *block_mark(const GlintLook *g, int by, int bx) {
    int y = MIN((by + 1) * LOOK_BLOCK, g->k->h) - 1, x = MIN((bx + 1) * LOOK_BLOCK, g->k->w) - 1;
    return (u32 *)g->score.p + ((size_t)(g->score.d - 1) * (size_t)g->k->h + (size_t)y) * (size_t)g->k->w + (size_t)x;
}
static void look_block(const GlintLook *g, int by, int bx) {
    EngineLook *k = g->k;
    int y0 = by * LOOK_BLOCK, x0 = bx * LOOK_BLOCK, y1 = MIN(y0 + LOOK_BLOCK, k->h), n = MIN(LOOK_BLOCK, k->w - x0);
    for (int y = y0; y < y1; y++) {
        float best[LOOK_BLOCK];
        for (int x = 0; x < n; x++) best[x] = -30;
        for (int z = 0; z < g->score.d; z++) row_max(best, (const float *)g->score.p + ((size_t)z * (size_t)k->h + (size_t)y) * (size_t)k->w + (size_t)x0, n);
        for (int x = 0; x < n; x++) k->answer[(size_t)y * (size_t)k->w + (size_t)(x0 + x)] = (u8)(255 / (1 + expf(-best[x])));
    }
    __atomic_store_n(&k->done[by * k->bw + bx], 1, __ATOMIC_RELEASE);
}
static void glint_look_thread(void *arg) {
    GlintLook *g = arg;
    EngineLook *k = g->k;
    size_t n = (size_t)k->h * (size_t)k->w;
    float *top = malloc(n * sizeof(float));
    if (top) {
        memcpy(top, g->norm.p, n * sizeof(float));
        for (int z = 1; z < g->norm.d; z++) for (int y = 0; y < k->h; y++) row_max(top + (size_t)y * (size_t)k->w, (const float *)arr_plane(g->norm, z) + (size_t)y * (size_t)k->w, k->w);
        look_picture(k, top, 0.6, 0.998);
        free(top);
    }
    for (int left = 1; left && __atomic_load_n(&g->stop, __ATOMIC_ACQUIRE) < 2;) {
        bool last = __atomic_load_n(&g->stop, __ATOMIC_ACQUIRE) == 1;       /* the network is ready: what is there now is all */
        left = 0;
        for (int b = 0; b < k->bh * k->bw; b++) {
            if (k->done[b]) continue;
            if (__atomic_load_n(block_mark(g, b / k->bw, b % k->bw), __ATOMIC_ACQUIRE) == MARK) { left = 1; continue; }
            look_block(g, b / k->bw, b % k->bw);
        }
        if (last) break;
        if (left) sleep_ms(15);
    }
    while (!__atomic_load_n(&g->stop, __ATOMIC_ACQUIRE)) sleep_ms(5);       /* the arrays are still in use */
    mem_free(g->norm.p); mem_free(g->score.p);
    engine_look_release(k);
    free(g);
}
static GlintLook *glint_look_start(EngineLook *k, Arr norm) {
    GlintLook *g = k && k->answer && k->h == norm.h && k->w == norm.w ? calloc(1, sizeof *g) : NULL;
    if (!g) return NULL;
    g->k = k; g->norm = norm;
    g->score = (Arr){ F32, norm.d, norm.h, norm.w, NEW_RAW(float, arr_count(norm)) };
    for (int y = 0; y < k->bh; y++) for (int x = 0; x < k->bw; x++) *block_mark(g, y, x) = MARK;
    mem_disown(g->score.p); mem_disown(g->norm.p);
    __atomic_add_fetch(&k->refs, 1, __ATOMIC_ACQ_REL);
    thread_start(glint_look_thread, g);
    return g;
}

/* the maximum projection of the LoG image, which the window needs anyway ("max projection"), as the picture; made while
   the local maxima are looked for */
typedef struct { EngineLook *k; Arr top; int ready; } LogLook;
static void log_look_thread(void *arg) {
    LogLook *g = arg;
    size_t n = arr_count(g->top);
    float *v = malloc(n * sizeof(float));
    if (v) { for (size_t i = 0; i < n; i++) v[i] = ((const u16 *)g->top.p)[i]; look_picture(g->k, v, 0.6, 0.998); free(v); }
    __atomic_store_n(&g->ready, 1, __ATOMIC_RELEASE);
}
EngineDetect engine_detect(Arr stack, const double scale_nm[3], const double radius_nm[3], EngineLook *look) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    SpotSettings st = spot_defaults();
    for (int i = 0; i < 3; i++) { st.scale[i] = scale_nm[i]; st.spot_radius[i] = radius_nm[i]; }
    double px[3];
    spot_radius_px(&st, px);
    EngineDetect d = {0};
    d.log = log_filter(s, px);
    check_cancel();
    LogLook g = { look, {0}, 0 };
    if (look && d.log.type == U16 && look->h == d.log.h && look->w == d.log.w) {
        g.top = max_project_all_cores(d.log);
        thread_start(log_look_thread, &g);
    }
    Guard guard;
    char *volatile problem = NULL;
    if (TRY(&guard)) { d.maxima = local_maxima(d.log, px); guard_ok(&guard); } else problem = str_dup(guard.message);
    if (g.top.p) {
        while (!__atomic_load_n(&g.ready, __ATOMIC_ACQUIRE)) sleep_ms(1);
        d.log_projection = g.top;
    }
    if (problem) fail("%s", problem);
    if (copied) arr_free(&s);
    return d;
}
void engine_models_folders(const char *chosen, const char *worked) { models_folders(chosen, worked); }
const char *engine_models_found_in(void) { return models_found_in(); }
EngineGlint engine_glint(const Arr *stacks, int n, int target, const char *network_file, EngineLook *look) {
    static Glint *net;
    static char *net_file;
    if (n < 1 || target < 0 || target >= n) fail("Read an image first.");
    if (n > 8) fail("Glint: at most 8 spot channels");
    for (int k = 0; k < n; k++) {
        if (!stacks[k].p || stacks[k].d < 2) fail("Glint needs the z-stacks of the spot channels: read an image first.");
        if (stacks[k].d != stacks[0].d || stacks[k].h != stacks[0].h || stacks[k].w != stacks[0].w) fail("Glint: the spot channels do not have the same size.");
    }
    char *file = network_file && *network_file ? str_dup(network_file) : find_weights(GLINT_FILE, NULL, NULL);
    if (!file_exists(file)) fail("The model file %s was not found.", file);
    if (!net || !str_eq(net_file, file)) {
        glint_free(net);
        net = NULL;
        net = glint_load(file);
        net_file = file;
    }
    glint_use_card(cuda_start());
    Arr norm[8];
    for (int k = 0; k < n; k++) {
        bool copied;
        Arr s = as_u16(stacks[k], &copied);
        norm[k] = glint_normalise(s);
        if (copied) arr_free(&s);
        check_cancel();
    }
    GlintLook *g = glint_look_start(look, norm[target]);
    Arr score = g ? g->score : (Arr){0};
    GlintPeaks found = {0};
    Guard guard;
    char *volatile problem = NULL;
    if (TRY(&guard)) { found = glint_candidates(net, norm, n, target, NULL, g ? &score : NULL); guard_ok(&guard); } else problem = str_dup(guard.message);
    glint_rest();
    for (int k = 0; k < n; k++) if (!g || k != target) arr_free(&norm[k]);
    if (g) __atomic_store_n(&g->stop, problem ? 2 : 1, __ATOMIC_RELEASE);         /* the thread frees what it looks at when it is ready; nobody waits */
    if (problem) fail("%s", problem);
    EngineGlint out = {0};
    out.cut = glint_valley(&found, NULL, stacks[0].h, stacks[0].w, &out.candidates);
    out.no_valley = out.cut == GLINT_NO_VALLEY;
    out.on_card = found.tiles_card > 0;
    out.spots = glint_spots(&found, out.cut, stacks[0].d, stacks[0].h, stacks[0].w);
    out.all = NEW(EngineCandidate, found.n + 1);
    for (int i = 0; i < found.n; i++) { const GlintPeak *p = &found.v[i]; out.all[i] = (EngineCandidate){ (float)p->z, (float)p->y, (float)p->x, p->score }; }
    mem_free(found.v);
    return out;
}
/* ---- what a decomposition saw ---- */
void engine_land_release(EngineLand *k) {
    if (!k || __atomic_sub_fetch(&k->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    for (int i = 0; i < k->n; i++) free(k->cut[i].v);
    free(k->cut); free(k->spot); free(k);
}
typedef struct { EngineLand *k; Arr stack; } LandJob;
static void land_thread(void *arg) {
    LandJob *j = arg;
    EngineLand *k = j->k;
    for (int i = 0; i < k->n; i++) {
        EngineCut *c = &k->cut[i];
        c->v = malloc(sizeof(u16) * (size_t)c->d * (size_t)c->h * (size_t)c->w);
        if (c->v) for (int z = 0; z < c->d; z++) for (int y = 0; y < c->h; y++)
            memcpy(c->v + ((size_t)z * (size_t)c->h + (size_t)y) * (size_t)c->w, (const u16 *)arr_plane(j->stack, c->z0 + z) + (size_t)(c->y0 + y) * (size_t)j->stack.w + c->x0, sizeof(u16) * (size_t)c->w);
    }
    mem_free(j->stack.p);
    __atomic_store_n(&k->ready, 1, __ATOMIC_RELEASE);
    engine_land_release(k);
    free(j);
}
static EngineLand *land_start(Decomposition *d, const double scale_nm[3]) {
    enum { AROUND = 12, PLANES = 6 };
    EngineLand *k = d->denoised.p && d->fit.status > 0 && d->regions.n ? calloc(1, sizeof *k) : NULL;
    LandJob *j = k ? calloc(1, sizeof *j) : NULL;
    if (j) k->cut = calloc((size_t)d->regions.n, sizeof *k->cut);
    if (!j || !k->cut) { free(k); free(j); arr_free(&d->denoised); return NULL; }
    const i64 *m = d->spots.v + (size_t)d->spots.n * 3;      /* the molecules of the regions are the last ones, region after region */
    for (int i = d->regions.n - 1; i >= 0; i--) {
        i64 lo[3], hi[3];
        int n = (int)d->regions.v[(size_t)i * (size_t)d->regions.cols + 3], size[3] = { d->denoised.d, d->denoised.h, d->denoised.w };
        m -= (size_t)n * 3;
        for (int a = 0; a < 3; a++) {
            lo[a] = hi[a] = m[a];
            for (int g = 1; g < n; g++) { lo[a] = MIN(lo[a], m[g * 3 + a]); hi[a] = MAX(hi[a], m[g * 3 + a]); }
            lo[a] = MAX(lo[a] - (a ? AROUND : PLANES), 0); hi[a] = MIN(hi[a] + (a ? AROUND : PLANES) + 1, size[a]);
        }
        k->cut[i] = (EngineCut){ (int)lo[0], (int)lo[1], (int)lo[2], (int)(hi[0] - lo[0]), (int)(hi[1] - lo[1]), (int)(hi[2] - lo[2]), NULL };
    }
    k->n = d->regions.n; k->refs = 2;
    k->voxel_z = scale_nm[0]; k->voxel_yx = scale_nm[2]; k->sigma_z = d->fit.sigma_z; k->sigma_yx = d->fit.sigma_yx;
    k->amplitude = d->fit.amplitude; k->background = d->fit.background; k->level = (double)d->region_threshold;
    const Arr *spot = &d->reference;
    size_t plane = (size_t)spot->h * (size_t)spot->w;
    k->spot = spot->p ? calloc(plane + 1, sizeof *k->spot) : NULL;
    if (k->spot) {
        const u16 *v = spot->p;
        k->spot_h = spot->h; k->spot_w = spot->w;
        for (int z = 0; z < spot->d; z++) for (size_t i = 0; i < plane; i++, v++) k->spot[i] = MAX(k->spot[i], *v);
    }
    j->k = k; j->stack = d->denoised;
    mem_disown(d->denoised.p);
    d->denoised.p = NULL;
    thread_start(land_thread, j);
    return k;
}
EngineDecompose engine_decompose(Arr stack, Table spots, const double scale_nm[3], const double radius_nm[3], double alpha, double beta, double gamma, bool want_land) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    SpotSettings st = spot_defaults();
    for (int i = 0; i < 3; i++) { st.scale[i] = scale_nm[i]; st.spot_radius[i] = radius_nm[i]; }
    st.alpha = alpha; st.beta = beta; st.gamma = gamma;
    Decomposition d = decompose_spots(s, spots, &st, want_land);
    if (copied) arr_free(&s);
    /* the window wants z, y, x, nb_rna, area of the regions */
    EngineDecompose out = { d.spots, { NULL, d.regions.n, 5 }, NULL };
    out.regions.v = NEW(i64, (size_t)d.regions.n * 5 + 1);
    for (int i = 0; i < d.regions.n; i++) memcpy(out.regions.v + (size_t)i * 5, d.regions.v + (size_t)i * (size_t)d.regions.cols, 5 * sizeof(i64));
    if (want_land) out.land = land_start(&d, scale_nm);
    mem_free(d.regions.v);
    arr_free(&d.reference);
    return out;
}
