/* pipeline.c - the steps, image by image: buddy/pipeline.py with image.py (img.json), experiment.py (models), paths.py
   (file names) and the image loop, progress and time estimate of the napari panel (_pipeline_widget.py).

   Small strings and JSON values made while an image is processed are not freed one by one; the stacks are. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "pipeline.h"
#include "engine_internal.h"
#include "imgproc.h"
#include "deflate.h"
#include "omnipose.h"
#include "cleanup.h"
#include "buds.h"
#include "spots.h"
#include "glint.h"
#include "align.h"
#define EDGE_CELLS_FILE "DIC_masks_align.tif"      /* clean-up without removing the cells at the edge: only for the alignment */
#include "cuda.h"
#include "reading.h"
#include "quant.h"

/* ================================================================================ the two parts written elsewhere */
/* Joined with reading.c and quant.c.

   step_read: read_image() of pipeline.py without img.json. Reads <inputdir>/<source> (a .vsi or a TIFF stack) and the
   DIC image <inputdir>/<dic> (dic = NULL: the DIC channel of the stack), and writes into `folder` (it exists):
   <channel>.tif for every channel of the config found in the file (OME-TIFF z-stacks), DIC.tif and
   projections/<channel>_max.tif. Fails with a clear message when nothing can be read. */
static ReadResult step_read(const Config *c, const char *source, const char *dic, const char *folder) {
    char *file = path_join(c->inputdir, source), *dic_file = dic ? path_join(c->inputdir, dic) : NULL;
    ReadResult r = read_step(file, dic_file, folder, c->channels, c->flat);
    mem_free(file); mem_free(dic_file);
    return r;
}
/* count_spots(), flag_cells() and assign_cell_cycle() of pipeline.py for the image in `folder` (quant.c) */
static void step_count(const Config *c, const char *folder, const StrList *channels, Json *results) {
    Json *cfg = json_dict();
    json_set(cfg, "cell_flags", json_copy(c->cell_flags));
    json_set(cfg, "cell_cycle", json_copy(c->cell_cycle));
    json_set(cfg, "bud_classification", json_copy(c->bud));
    json_set(cfg, "parameters", json_copy(c->flat));
    QuantResults q = {0};
    count_step(folder, cfg, *channels, &q);
    if (q.cell_flags) json_set(results, "cell_flags", q.cell_flags);
    if (q.cell_cycle) json_set(results, "cell_cycle", q.cell_cycle);
}

/* ================================================================================================== small helpers */
static char *in(const char *folder, const char *name) { return path_join(folder, name); }
static char *in2(const char *folder, const char *channel, const char *suffix) {
    char *name = str_fmt("%s%s", channel, suffix), *p = path_join(folder, name);
    mem_free(name);
    return p;
}
#define CORRECTED_CELLS "corrected/DIC_corrected_masks.tif"
#define CORRECTED_NUCLEI "corrected/DAPI_corrected_masks.tif"
#define CORRECTED_BUDS "corrected/bud_corrected_masks.tif"

static const char *const STEP_LABEL[] = { "Read", "Segment", "Spots", "Reassign" };
static const char *const STEP_TITLE[] = { "Read", "Segment", "Spots + buds + counts", "Reassign spots" };
static const char *const STEP_OF_FILE_1 = "step 1 (read)", *const STEP_OF_FILE_2 = "step 2 (segment)", *const STEP_OF_FILE_3 = "step 3 (spots)";

static struct {
    volatile int stop;
    EngineNotify notify; void *user;
    EngineStep step;
    int done, total, failed;
} R;

static void emit(EngineEventKind kind, double seconds_left, const char *text) {
    if (!R.notify) return;
    EngineEvent e = { kind, R.step, R.done, R.total, R.failed, seconds_left, text };
    R.notify(&e, R.user);
}
/* what is being done right now (pipeline.progress_callback) */
static void report(const char *stem, const char *what) {
    char text[512];
    snprintf(text, sizeof text, "%s: %s", stem, what);
    emit(ENGINE_DETAIL, -1, text);
    check_cancel();
}

/* ---- small pictures for the live view (see engine.h). malloc, not mem: they go to another thread ---- */
void (*engine_preview)(EnginePreview *p);
static double preview_seconds;                              /* what the pictures cost, for the log */
void engine_preview_free(EnginePreview *p) { if (p) { free(p->pic); free(p->labels); free(p->xy); free(p); } }
enum { PREVIEW_MOST = 768 };                                /* pixels along the longest side */
static EnginePreview *preview_new(PreviewKind kind, const char *stem, const char *name, int h, int w) {
    EnginePreview *p = engine_preview && !cancel_requested ? calloc(1, sizeof *p) : NULL;
    if (!p) return NULL;
    p->kind = kind;
    snprintf(p->image, sizeof p->image, "%s", stem);
    snprintf(p->name, sizeof p->name, "%s", name);
    p->step = MAX((MAX(h, w) + PREVIEW_MOST - 1) / PREVIEW_MOST, 1);
    p->w = w / p->step; p->h = h / p->step;
    return p;
}
static void preview_image(const char *stem) { EnginePreview *p = preview_new(PREVIEW_IMAGE, stem, "", 0, 0); if (p) engine_preview(p); }
static int by_value(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
/* a: one plane. The brightest pixel of every block for fluorescence (spots stay visible), the first one for DIC */
static void preview_picture(const char *stem, const char *name, const char *colormap, Arr a) {
    if (!engine_preview || !a.p || (a.type != U16 && a.type != F32 && a.type != U8)) return;
    EnginePreview *p = preview_new(PREVIEW_PICTURE, stem, name, a.h, a.w);
    if (!p) return;
    size_t n = (size_t)p->w * (size_t)p->h;
    float *v = malloc(sizeof(float) * (n + 1)), *some = malloc(sizeof(float) * (n / 16 + 2));
    p->pic = malloc(n + 1);
    if (!v || !some || !p->pic || !n) { free(v); free(some); engine_preview_free(p); return; }
    snprintf(p->colormap, sizeof p->colormap, "%s", colormap);
    bool dic = str_eq(name, "DIC"), dapi = str_eq(name, "DAPI");
    int s = p->step;
    for (int y = 0; y < p->h; y++) for (int x = 0; x < p->w; x++) {
        float best = -1e30f;
        for (int b = 0; b < (dic ? 1 : s); b++) {
            size_t at = (size_t)(y * s + b) * (size_t)a.w + (size_t)(x * s);
            for (int c = 0; c < (dic ? 1 : s); c++) {
                float q = a.type == U16 ? ((const u16 *)a.p)[at + (size_t)c] : a.type == F32 ? ((const float *)a.p)[at + (size_t)c] : ((const u8 *)a.p)[at + (size_t)c];
                if (q > best) best = q;
            }
        }
        v[(size_t)y * (size_t)p->w + (size_t)x] = best;
    }
    int m = 0;
    for (size_t i = 0; i < n; i += 17) some[m++] = v[i];
    qsort(some, (size_t)m, sizeof(float), by_value);
    double lo = some[(int)(m * (dic ? 0.005 : dapi ? 0.6 : 0.7))], hi = some[MIN((int)(m * (dic ? 0.998 : 0.999)), m - 1)];
    if (hi <= lo) hi = lo + 1;
    for (size_t i = 0; i < n; i++) { double t = (v[i] - lo) / (hi - lo); p->pic[i] = (u8)(CLAMP(t, 0, 1) * 255 + 0.5); }
    free(v); free(some);
    engine_preview(p);
}
static void preview_file(const char *stem, const char *name, const char *colormap, const char *path) {
    if (!engine_preview || !file_exists(path)) return;
    Guard g;                                                 /* only a picture: whatever is wrong with the file, the step goes on */
    if (TRY(&g)) { Arr a = tiff_read(path); if (a.d == 1) preview_picture(stem, name, colormap, a); arr_free(&a); guard_ok(&g); }
}
static void preview_masks(PreviewKind kind, const char *stem, const i32 *labels, const u8 *buds, int h, int w, int count) {
    EnginePreview *p = preview_new(kind, stem, "", h, w);
    if (!p) return;
    p->labels = malloc(sizeof(i32) * ((size_t)p->w * (size_t)p->h + 1));
    if (!p->labels) { engine_preview_free(p); return; }
    for (int y = 0; y < p->h; y++) for (int x = 0; x < p->w; x++) {
        size_t i = (size_t)(y * p->step) * (size_t)w + (size_t)(x * p->step);
        p->labels[(size_t)y * (size_t)p->w + (size_t)x] = buds ? buds[i] == BUD : labels[i];
    }
    p->n = count;
    if (labels) {                                            /* how many there are: the clean-up leaves gaps in the numbers */
        i32 top = max_label(labels, (size_t)h * (size_t)w);
        u8 *seen = calloc((size_t)MAX(top, 0) + 1, 1);
        for (size_t i = 0; seen && i < (size_t)h * (size_t)w; i++) if (labels[i] > 0 && !seen[labels[i]]) { seen[labels[i]] = 1; p->cells++; }
        if (count < 0) p->n = p->cells;
        free(seen);
    }
    engine_preview(p);
}
/* v: z, y, x and perhaps more columns */
static void preview_spots(const char *stem, const char *channel, const i64 *v, int n, int cols, int h, int w) {
    EnginePreview *p = preview_new(PREVIEW_SPOTS, stem, channel, h, w);
    if (!p) return;
    p->xy = malloc(sizeof(float) * 2 * ((size_t)n + 1));
    if (!p->xy) { engine_preview_free(p); return; }
    for (int i = 0; i < n; i++) {
        p->xy[2 * i] = ((float)v[(size_t)i * (size_t)cols + 2] + 0.5f) / (float)p->step;
        p->xy[2 * i + 1] = ((float)v[(size_t)i * (size_t)cols + 1] + 0.5f) / (float)p->step;
    }
    p->n = n;
    engine_preview(p);
}
static void preview_shift(const char *stem, int dy, int dx, int h, int w) {
    EnginePreview *p = preview_new(PREVIEW_SHIFT, stem, "", h, w);
    if (!p) return;
    p->dy = (double)dy / p->step; p->dx = (double)dx / p->step;
    engine_preview(p);
}
/* only when somebody looks; the time is added up */
#define PREVIEW(call) do { if (engine_preview) { double t_ = now(); call; preview_seconds += now() - t_; } } while (0)
static void need(const char *path, const char *step) {
    if (!file_exists(path)) fail("%s is missing: it is written by %s - run that step for this image first", path, step);
}
static Json *dict_in(Json *d, const char *key) {            /* d[key], made when absent */
    Json *v = json_get(d, key);
    if (!v || v->type != J_DICT) { v = json_dict(); json_set(d, key, v); }
    return v;
}
static void doubles(const Json *list, double *out, int n, const char *what) {
    if (!list || list->type != J_LIST || list->n != n) fail("config: \"%s\" must be a list of %d numbers", what, n);
    for (int i = 0; i < n; i++) out[i] = json_num(list->v[i], 0);
}
static float *as_float(Arr a) { Arr f = arr_to(a, F32); return f.p; }

/* ---- the time estimate of the napari panel (_pipeline_widget.Estimate) ---- */
typedef struct { int left; double prior, sum; int n; } Phase;
typedef struct { Phase phase[2]; int phases, total, done; double last; } Estimate;
static void format_seconds(char out[32], double s) {
    if (s < 60) snprintf(out, 32, "%d s", MAX(1, (int)round_even(s)));
    else if (s < 3600) snprintf(out, 32, "%d min", (int)round_even(s / 60));
    else snprintf(out, 32, "%.1f h", s / 3600);
}
static void estimate_done(Estimate *e, int phase) {
    double t = now();
    e->phase[phase].sum += t - e->last; e->phase[phase].n++; e->phase[phase].left--;
    e->done++; e->last = t;
}
static double estimate_left(const Estimate *e) {              /* < 0: not known */
    double total = 0;
    for (int i = 0; i < e->phases; i++) {
        const Phase *p = &e->phase[i];
        if (p->left <= 0) continue;
        double weight = p->prior > 0 ? 2 : 0;                  /* the prior counts as two images */
        if (p->n + weight == 0) return -1;
        total += p->left * (p->prior * weight + p->sum) / (weight + p->n);
    }
    return total;
}
static void progress(const Estimate *e, const char *label) {
    double left = estimate_left(e);
    char t[32], text[256];
    format_seconds(t, left);
    if (left < 0) snprintf(text, sizeof text, "%s: %d/%d \xc2\xb7 estimating...", label, e->done, e->total);
    else if (left < 1) snprintf(text, sizeof text, "%s: %d/%d \xc2\xb7 almost done", label, e->done, e->total);
    else snprintf(text, sizeof text, "%s: %d/%d \xc2\xb7 about %s left", label, e->done, e->total, t);
    R.done = e->done; R.total = e->total;
    emit(ENGINE_PROGRESS, left, text);
}
/* median time per image of earlier runs: the sum of `keys` in img.json -> time; 0 when there is none */
static double prior_seconds(const char *outputdir, const char *const *keys, int n_keys) {
    struct { double *v; int n, cap; } totals = {0};
    if (!dir_exists(outputdir)) return 0;
    StrList names = dir_list(outputdir);
    for (int i = 0; i < names.n; i++) {
        char *folder = path_join(outputdir, names.v[i]), *file = in(folder, "img.json");
        Guard g;
        if (file_exists(file) && TRY(&g)) {
            const Json *times = json_get(json_load(file), "time");
            double sum = 0; int found = 0;
            for (int k = 0; k < n_keys; k++) { const Json *v = json_get(times, keys[k]); if (v && v->type == J_NUM) { sum += v->num; found++; } }
            guard_ok(&g);
            if (found) PUSH(totals, sum);
        }
    }
    return totals.n ? median_f64(totals.v, (size_t)totals.n) : 0;
}

/* ============================================================================================ img.json (image.py) */
typedef struct {
    char *folder, *stem;
    Json *meta;                    /* vsi_file, cell_file, stem, savepath, parameters, segmentation, results, time */
    Json *results, *time;
} Image;

static void image_init(Image *im, const char *folder, Json *meta) {
    im->folder = path_full(folder);
    im->meta = meta;
    json_set(meta, "savepath", json_str(im->folder));
    im->stem = str_dup(json_text(json_get(meta, "stem"), path_name(im->folder)));
    im->results = dict_in(meta, "results");
    im->time = dict_in(meta, "time");
}
static Image image_load(const char *folder) {
    Image im = {0};
    char *file = in(folder, "img.json");
    Json *meta = json_load(file);
    if (meta->type != J_DICT) fail("%s: not an img.json file", file);
    const char *stored = json_text(json_get(meta, "savepath"), NULL);
    char *full = path_full(folder);
    if (stored) {
        char *was = path_full(stored);
        if (!str_eq(was, full)) log_line("image folder moved: img.json says %s, using %s", stored, full);
    }
    image_init(&im, folder, meta);
    return im;
}
/* Image.record_settings */
static void image_record(Image *im, const Config *c, EngineStep step) {
    static const char *const names[] = { "read", "segment", "spots" };
    json_set(dict_in(im->results, "settings"), names[step], engine_step_settings(c, step));
    json_set(im->meta, "parameters", json_copy(c->flat));
}
/* Image.save_json */
static void image_save(Image *im, const char *stage) {
    static const char *const keys[] = { "vsi_file", "cell_file", "stem", "savepath", "parameters", "segmentation", "results", "time" };
    char *file = in(im->folder, "img.json");
    log_line("saving metadata to file: %s", file);
    Json *out = json_dict();
    for (int i = 0; i < COUNT(keys); i++) {
        Json *v = json_get(im->meta, keys[i]);
        if (v) json_set(out, keys[i], v);
        else if (i == 1) json_set(out, keys[i], json_null());
    }
    json_set(out, "last_run", json_str(stage));
    char *text = json_dump(out, 4, true);
    file_write(file, text, strlen(text));
    mem_free(text);
}
static void set_time(Image *im, const char *key, double seconds) { json_set(im->time, key, json_float(seconds)); }
static StrList fluorescence_channels(const Config *c) {
    StrList l = {0};
    for (int i = 0; i < c->channels->n; i++) if (!str_eq(c->channels->keys[i], "DAPI")) PUSH(l, c->channels->keys[i]);
    return l;
}
static void save_max(const char *folder, const char *name, Arr stack) {
    if (stack.d < 1) return;
    char *dir = in(folder, "projections"), *file = in2(dir, name, "_max.tif");
    make_dirs(dir);
    Arr m = max_project(stack);
    tiff_write(file, m, NULL);
    arr_free(&m);
}

/* ============================================================================================ models (experiment.py) */
static struct {
    Net *cells, *nuclei;
    char *cells_name, *nuclei_name;
    BudModel bud; bool bud_loaded; char *bud_key;
    Glint *glint; char *glint_file;
    bool gpu;
} M;

/* Where the model files are looked for besides the folder "models" next to the program: the folder chosen in the window
   (or with --models) and the folder they were last found in (the program may have been moved away from its models). */
static char models_chosen[2048], models_worked[2048], models_found[2048];
void models_folders(const char *chosen, const char *worked) {
    snprintf(models_chosen, sizeof models_chosen, "%s", chosen ? chosen : "");
    snprintf(models_worked, sizeof models_worked, "%s", worked ? worked : "");
}
const char *models_found_in(void) { return models_found; }
char *find_weights(const char *file, const char *extra_dir, const char *url) {
    char *exe = exe_dir(), *home = home_dir();
    char *up = path_dir(exe);
    char *dirs[7] = { path_join(exe, "models"), str_dup(exe), *models_chosen ? str_dup(models_chosen) : NULL, *models_worked ? str_dup(models_worked) : NULL,
                      path_join(home, ".cellpose/models"), extra_dir && *extra_dir ? str_dup(extra_dir) : NULL,
                      path_join(up, "models") };                /* desktop/../models: buddy's own models folder in a source tree */
    for (int i = 0; i < 7; i++) {
        if (!dirs[i]) continue;
        char *p = path_join(dirs[i], file);
        if (file_exists(p) && file_size(p) > 1000) {
            if (i != 4 && i != 5) snprintf(models_found, sizeof models_found, "%s", dirs[i]);
            return p;
        }
    }
    if (*models_chosen) dirs[0] = dirs[2];                    /* downloads and the message name the chosen folder */
    char *target = path_join(extra_dir && *extra_dir ? extra_dir : dirs[0], file);
    if (url) {
        Guard g;
        volatile bool ok = false;
        if (TRY(&g)) {
            char *dir = path_dir(target), *part = str_fmt("%s.part", target);
            make_dirs(dir);
            log_line("%s was not found in %s%s%s: downloading it (once) from %s", file, dirs[0], dirs[5] ? " or " : "", dirs[5] ? dirs[5] : "", url);
            const char *argv[] = { "curl", "-L", "--fail", "--silent", "--show-error", "-o", part, url, NULL };
            int code = run_command(argv);
            if (code == 0 && file_exists(part) && file_size(part) > 1000000) ok = file_rename(part, target);
            else { log_line("..download failed (curl %s)", code < 0 ? "is not on this computer" : "reported an error"); if (file_exists(part)) file_delete(part); }
            guard_ok(&g);
        }
        if (ok && file_exists(target)) return target;
    }
    fail("The model file %s was not found in %s.%s%s\nChoose the folder that holds the models (\"models folder\" in the buddy pipeline panel, or --models), "
         "or put the file in that folder, and run the step again.", file, dirs[0], url ? "\nIt can be downloaded from " : "", url ? url : "");
}

static void gpu_setup(const Config *c) {
    bool wanted = json_true(json_get(c->flat, "use_gpu"), true);
    cuda_enable(wanted);
    M.gpu = wanted && cuda_start();
    if (wanted && !M.gpu) log_line("use_gpu is true, but no NVIDIA graphics card can be used (%s) - running on the processor", cuda_problem());
    else if (M.gpu) log_line("networks run on the graphics card: %s", cuda_name());
}
static Net *omnipose_net(const char *model, const char *what) {
    char *file = str_fmt("%storch_0", model), *url = str_fmt("https://www.cellpose.org/models/%s", file);
    char *path = find_weights(file, NULL, url);
    Weights *w = weights_load(path);
    Net *net = net_omnipose(w, what);
    weights_free(w);
    return net;
}
static void load_omnipose(const Config *c) {
    const char *cm = json_text(json_get(c->omni, "cell_model"), "cyto2_omni"), *nm = json_text(json_get(c->omni, "nucleus_model"), "nuclei");
    if (M.cells && str_eq(M.cells_name, cm) && M.nuclei && str_eq(M.nuclei_name, nm)) return;
    log_line("loading Omnipose models (cells: %s, nuclei: %s) on %s", cm, nm, M.gpu ? "GPU" : "CPU");
    if (M.cells) net_free(M.cells);
    if (M.nuclei) net_free(M.nuclei);
    M.cells = M.nuclei = NULL;
    M.cells = omnipose_net(cm, "cells"); M.cells_name = str_dup(cm);
    M.nuclei = omnipose_net(nm, "nuclei"); M.nuclei_name = str_dup(nm);
}
static void load_bud_model(const Config *c) {
    const char *name = json_text(json_get(c->bud, "model"), "DIC_DAPI_only"), *dir = json_text(json_get(c->bud, "weights_dir"), NULL);
    char *key = str_fmt("%s|%s", name, dir ? dir : "");
    if (!(M.bud_loaded && str_eq(M.bud_key, key))) {
        const char *file = bud_model_file(name);
        if (!file) fail("unknown bud model '%s', choose one of DIC_DAPI_only, with_ASH1CLB2", name);
        char *url = str_fmt("https://github.com/Tutuccilab/buddy/releases/download/bud-models/%s", file);
        if (M.bud_loaded && M.bud.net) net_free(M.bud.net);
        M.bud_loaded = false;
        M.bud = bud_model_load(name, find_weights(file, dir, url));
        M.bud_loaded = true; M.bud_key = key;
        log_line("bud model %s loaded", name);
    }
    M.bud.snap = json_true(json_get(c->bud, "snap"), true);
    const Json *turn = json_get(c->bud, "dic_rotation");
    M.bud.dic_rotation = json_is_null(turn) ? -1 : (int)json_num(turn, 0) % 4;
}

/* "detector": "network" in the block "spots": Glint instead of the threshold on the LoG-filtered image */
static bool uses_glint(const Config *c) { return str_eq(json_text(json_get(c->flat, "detector"), "threshold"), "network"); }
static void load_glint(const Config *c) {
    const char *given = json_text(json_get(json_get(c->flat, "network"), "path"), NULL);
    char *file = given && *given ? str_dup(given) : find_weights(GLINT_FILE, NULL, NULL);
    if (!file_exists(file)) fail("The Glint network %s (\"network\" -> \"path\" in the config) was not found.", file);
    if (M.glint && str_eq(M.glint_file, file)) return;
    glint_free(M.glint);
    M.glint = NULL;
    M.glint = glint_load(file); M.glint_file = file;
    log_line("Glint network %s loaded", path_name(file));
}

/* ====================================================================================================== step 2 */
/* masks.omnipose_settings: preset, min size, what the config overrides, tile */
static Json *omnipose_params(const Config *c, bool nuclei) {
    Json *p = engine_preset(nuclei ? NULL : json_text(json_get(c->flat, "organism"), "S.cerevisiae"));
    Json *preset = json_copy(p);
    json_set(p, "min_size", json_copy(json_get(c->flat, nuclei ? "nuclei_min_size" : "min_size")));
    if (!json_true(json_get(c->omni, "use_preset"), false)) {
        const Json *over = json_get(c->omni, nuclei ? "nuclei" : "cells");
        for (int i = 0; over && i < over->n; i++) if (!json_equal(over->v[i], json_get(preset, over->keys[i]))) json_set(p, over->keys[i], json_copy(over->v[i]));
    }
    json_set(p, "tile", json_copy(json_get(c->omni, "tile")));
    static const char *const fixed[] = { "invert", "transparency", "omni", "cluster", "resample", "verbose", "augment", "affinity_seg", "channels" };
    for (int i = 0; i < COUNT(fixed); i++)
        if (!json_equal(json_get(p, fixed[i]), json_get(preset, fixed[i])) && !str_eq(fixed[i], "transparency") && !str_eq(fixed[i], "verbose"))
            fail("config \"segmentation/%s\": this program runs Omnipose with \"%s\" as in the preset only; remove that setting", nuclei ? "nuclei" : "cells", fixed[i]);
    return p;
}
static OmniSettings omni_settings(const Json *p) {
    OmniSettings s = {0};
    s.diameter = json_num(json_get(p, "diameter"), 0);
    s.rescale = json_num(json_get(p, "rescale"), 0);
    s.mask_threshold = json_num(json_get(p, "mask_threshold"), 0);
    s.flow_threshold = json_num(json_get(p, "flow_threshold"), 0);
    s.min_size = (int)json_num(json_get(p, "min_size"), 10);
    s.tile = json_true(json_get(p, "tile"), false);
    s.niter = (int)json_num(json_get(p, "niter"), 0);
    return s;
}
/* masks.save_masks: the plain name and a name that carries the settings */
static void save_masks(const char *folder, const i32 *masks, int h, int w, const char *plain, const char *prefix, const char *model, const Json *p) {
    Arr a = labels_arr(masks, h, w);
    char *file = in(folder, plain);
    tiff_write(file, a, NULL);
    Buf name = {0};
    static const char *const keys[] = { "channels", "diameter", "min_size", "mask_threshold", "flow_threshold" }, *const tags[] = { "chan", "diameter", "minsize", "mask", "flow" };
    buf_fmt(&name, "%smodel=%s", prefix, model);
    for (int i = 0; i < 5; i++) {
        Buf v = {0};
        json_python(&v, json_get(p, keys[i]));
        if (i == 0) { char *q = v.v, *o = v.v; for (; *q; q++) if (*q != ' ') *o++ = *q; *o = 0; }
        buf_fmt(&name, "_%s=%s", tags[i], v.v);
    }
    buf_str(&name, ".tif");
    char *named = in(folder, name.v);
    tiff_write(named, a, NULL);
    log_line("..written %s (and %s)", file, name.v);
    arr_free(&a);
}
static void segment_image(const Config *c, const char *folder) {
    Image im = image_load(folder);
    char *dapi_file = in(folder, "DAPI.tif"), *dic_file = in(folder, "DIC.tif");
    need(dapi_file, STEP_OF_FILE_1); need(dic_file, STEP_OF_FILE_1);
    report(im.stem, "loading stacks + masks");
    Arr dic_raw = tiff_read(dic_file), dapi_max = tiff_read_max(dapi_file);
    int h = dic_raw.h, w = dic_raw.w;
    if (dic_raw.d != 1) fail("%s: the DIC image must be one plane, this file has %d", dic_file, dic_raw.d);
    if (dapi_max.h != h || dapi_max.w != w)
        fail("the DIC image (%d x %d) and the DAPI stack (%d x %d) of %s differ in size: Omnipose needs them equal", w, h, dapi_max.w, dapi_max.h, im.stem);
    float *dic = as_float(dic_raw), *dapi = as_float(dapi_max);
    arr_free(&dic_raw); arr_free(&dapi_max);
    Json *seg = json_dict();
    json_set(seg, "cells", json_dict()); json_set(seg, "dapi", json_dict());
    json_set(im.meta, "segmentation", seg);

    PREVIEW(preview_picture(im.stem, "DIC", "gray", (Arr){ F32, 1, h, w, dic }));

    /* cells */
    report(im.stem, "segmenting cells (Omnipose)");
    double tic = now();
    Json *pc = omnipose_params(c, false);
    OmniSettings sc = omni_settings(pc);
    log_line("segmenting cells (Omnipose %s, tile=%s)", M.cells_name, sc.tile ? "True" : "False");
    i32 *cells = omnipose_run(M.cells, NULL, dic, h, w, &sc);
    log_line("..found %d cells", (int)max_label(cells, (size_t)h * (size_t)w));
    PREVIEW(preview_masks(PREVIEW_CELLS, im.stem, cells, NULL, h, w, -1));
    PREVIEW(preview_picture(im.stem, "DAPI", "blue", (Arr){ F32, 1, h, w, dapi }));
    Json *rec = json_copy(pc);
    json_set(rec, "model_type", json_str(M.cells_name));
    json_set(seg, "cells", rec);
    save_masks(folder, cells, h, w, "DIC_masks.tif", "DIC_masks.", M.cells_name, pc);
    set_time(&im, "02-segment-cells", now() - tic);

    /* nuclei */
    report(im.stem, "segmenting nuclei (Omnipose)");
    tic = now();
    Json *pn = omnipose_params(c, true);
    OmniSettings sn = omni_settings(pn);
    log_line("segmenting nuclei (Omnipose %s, tile=%s)", M.nuclei_name, sn.tile ? "True" : "False");
    i32 *nuclei = omnipose_run(M.nuclei, dapi, NULL, h, w, &sn);
    log_line("..found %d nuclei", (int)max_label(nuclei, (size_t)h * (size_t)w));
    PREVIEW(preview_masks(PREVIEW_NUCLEI, im.stem, nuclei, NULL, h, w, -1));
    rec = json_copy(pn);
    json_set(rec, "model_type", json_str(M.nuclei_name));
    json_set(seg, "dapi", rec);
    save_masks(folder, nuclei, h, w, "DAPI_masks.tif", "DAPI_masks_", M.nuclei_name, pn);
    set_time(&im, "02-segment-dapi", now() - tic);

    /* clean-up */
    report(im.stem, "cleaning up the masks");
    tic = now();
    Arr cells_raw = labels_arr(cells, h, w), nuclei_raw = labels_arr(nuclei, h, w);       /* for their pixel types: Python keeps them */
    CleanUp cu = { (int)json_num(json_get(c->flat, "min_cell_area"), 20), (int)json_num(json_get(c->flat, "expand_px"), 0),
                   json_true(json_get(c->flat, "remove_edge_cells"), false), 0, 0, 0, 0 };
    log_line("postprocessing masks (min_cell_area=%d, expand_px=%d, remove_edge_cells=%s)", cu.min_cell_area, cu.expand_px, cu.remove_edge_cells ? "True" : "False");
    /* for the alignment in step 3: the same clean-up with the cells at the edge kept. Their spots are detected too, and
       without their cells the shift is pulled off. Only written when edge cells are removed. */
    char *with_edge = in(folder, EDGE_CELLS_FILE);
    if (cu.remove_edge_cells) {
        size_t count = (size_t)h * (size_t)w;
        i32 *cells2 = NEW_RAW(i32, count), *nuclei2 = NEW_RAW(i32, count);
        memcpy(cells2, cells, count * sizeof(i32)); memcpy(nuclei2, nuclei, count * sizeof(i32));
        CleanUp keep = cu;
        keep.remove_edge_cells = false;
        clean_up_masks(cells2, nuclei2, h, w, &keep);
        Arr e = labels_arr(cells2, h, w), e2 = arr_to(e, cells_raw.type);
        tiff_write(with_edge, e2, NULL);
        arr_free(&e); arr_free(&e2); mem_free(cells2); mem_free(nuclei2);
    } else if (file_exists(with_edge)) file_delete(with_edge);
    clean_up_masks(cells, nuclei, h, w, &cu);
    log_line("....%d cell(s) without DAPI signal removed, %d smaller than %d px, %d touching the image edge; %d DAPI mask(s) without a cell removed",
             cu.without_dapi, cu.too_small, cu.min_cell_area, cu.edge_cells_removed, cu.nuclei_without_cell);
    PREVIEW(preview_masks(PREVIEW_CELLS, im.stem, cells, NULL, h, w, -1));
    PREVIEW(preview_masks(PREVIEW_NUCLEI, im.stem, nuclei, NULL, h, w, -1));
    Json *pp = json_dict();
    json_set(pp, "min_cell_area", json_int(cu.min_cell_area));
    json_set(pp, "expand_px", json_int(cu.expand_px));
    json_set(pp, "remove_edge_cells", json_bool(cu.remove_edge_cells));
    json_set(pp, "edge_cells_removed", json_int(cu.edge_cells_removed));
    json_set(seg, "postprocess", pp);
    Arr a = labels_arr(nuclei, h, w), b = arr_to(a, nuclei_raw.type);
    tiff_write(in(folder, "DAPI_masks.tif"), b, NULL);
    arr_free(&a); arr_free(&b);
    a = labels_arr(cells, h, w); b = arr_to(a, cells_raw.type);
    tiff_write(in(folder, "DIC_masks_pp.tif"), b, NULL);
    arr_free(&a); arr_free(&b); arr_free(&cells_raw); arr_free(&nuclei_raw);
    set_time(&im, "02-segment-pp", now() - tic);
    mem_free(cells); mem_free(nuclei); mem_free(dic); mem_free(dapi);

    image_record(&im, c, STEP_SEGMENT);
    image_save(&im, "segment");
}

/* ====================================================================================================== step 3 */
static void write_spots_csv(const char *file, Table t) {
    Buf b = {0};
    buf_str(&b, ",z,y,x,intensity,filtered_intensity\n");
    for (int i = 0; i < t.n; i++) {
        buf_fmt(&b, "%d", i);
        for (int k = 0; k < t.cols; k++) buf_fmt(&b, ",%lld", (long long)t.v[(size_t)i * (size_t)t.cols + (size_t)k]);
        buf_str(&b, "\n");
    }
    file_write(file, b.v, b.n);
    mem_free(b.v);
}
static Json *alignment_json(const Alignment *a) {
    Json *j = json_dict();
    double m[2] = { a->mask_shift[0], a->mask_shift[1] }, s[2] = { a->spot_shift[0], a->spot_shift[1] }, t[2] = { a->target_h, a->target_w };
    json_set(j, "mask_shift", json_ints(m, 2));
    json_set(j, "spot_shift", json_ints(s, 2));
    json_set(j, "cell_mask_source", json_str("pp"));
    json_set(j, "target_shape", json_ints(t, 2));
    json_set(j, "n_spots", json_int(a->n_spots));
    return j;
}
static bool alignment_from(const Json *j, Alignment *a) {
    const Json *m = json_get(j, "mask_shift"), *s = json_get(j, "spot_shift"), *t = json_get(j, "target_shape");
    if (!j || j->type != J_DICT || !m || m->type != J_LIST || m->n != 2) return false;
    memset(a, 0, sizeof *a);
    for (int i = 0; i < 2; i++) {
        a->mask_shift[i] = (int)json_num(m->v[i], 0);
        a->spot_shift[i] = s && s->type == J_LIST && s->n == 2 ? (int)json_num(s->v[i], 0) : -a->mask_shift[i];
    }
    if (t && t->type == J_LIST && t->n == 2) { a->target_h = (int)json_num(t->v[0], 0); a->target_w = (int)json_num(t->v[1], 0); }
    a->n_spots = (int)json_num(json_get(j, "n_spots"), 0);
    a->from_pp = str_eq(json_text(json_get(j, "cell_mask_source"), ""), "pp");
    return true;
}

/* Writing the filtered stack (some hundreds of MB) takes about half a second in which nothing else has to wait: it
   is written by a thread of its own while the dense regions are worked out. The thread owns the pixels and the name. */
typedef struct { Arr a; char *path; volatile int done; char error[2048]; } Saving;
static void saving_thread(void *arg)
{
    Saving *s = arg;
    Guard g;
    if (TRY(&g)) { tiff_write(s->path, s->a, NULL); guard_ok(&g); }
    else memcpy(s->error, g.message, sizeof s->error);
    mem_free(s->a.p); mem_free(s->path);
    s->done = 1;
}
static Saving *saving_start(const char *path, Arr a)
{
    Saving *s = calloc(1, sizeof *s);                         /* not memory of a TRY block: it outlives an error in the step */
    if (!s) { tiff_write(path, a, NULL); arr_free(&a); return NULL; }
    s->path = str_dup(path); s->a = a;
    mem_disown(s->path); mem_disown(a.p);
    thread_start(saving_thread, s);
    return s;
}
static void saving_wait(Saving *s)
{
    if (!s) return;
    while (!s->done) sleep_ms(1);
    char text[2048];
    memcpy(text, s->error, sizeof text);
    free(s);
    if (text[0]) fail("%s", text);
}

/* ---- parts of the spot step that both detectors use ---- */
static Arr read_u16(const char *file) {
    Arr stack = tiff_read(file);
    if (stack.type != U16) { Arr u = arr_to(stack, U16); arr_free(&stack); stack = u; }
    return stack;
}
static void focus_record(Json *r, const char *ch, const Focus *f) {
    if (f->at_edge) log_line("....focus detection: max focus is too close to highest or lowest slice");
    json_set(r, "z_max_focus", json_int(f->z_max_focus));
    json_set(r, "ifx_1", json_int(f->ifx_1));
    json_set(r, "ifx_2", json_int(f->ifx_2));
    log_line("..channel %s: [%d, %d], max focus slice %d", ch, f->ifx_1, f->ifx_2, f->z_max_focus);
}
/* the filtered stack with the planes outside first <= z < last emptied, and its projection */
static void save_filtered(const char *folder, const char *ch, Arr filtered, int first, int last) {
    size_t plane = (size_t)filtered.h * (size_t)filtered.w * sizeof(u16);
    Arr selected = { U16, last - first, filtered.h, filtered.w, arr_plane(filtered, first) };
    char *name = str_fmt("%s_filtered", ch);
    if (selected.d > 0) save_max(folder, name, selected);
    memset(filtered.p, 0, plane * (size_t)first);
    memset(arr_plane(filtered, last), 0, plane * (size_t)(filtered.d - last));
    tiff_write(in2(folder, ch, "_filtered.tif"), filtered, NULL);
}
static void decompose_channel(Image *im, const char *ch, Arr stack, Table spots, const SpotSettings *s, Json *r) {
    const char *folder = im->folder;
    report(im->stem, str_fmt("decomposing dense spots (%s)", ch));
    Decomposition dc = decompose_spots(stack, spots, s, false);
    json_set(r, "decomposition_backend", json_str("cpu (C)"));
    npy_write(in2(folder, ch, "_decomposed_spots.npy"), dc.spots);
    npy_write(in2(folder, ch, "_dense_regions.npy"), dc.regions);
    tiff_write(in2(folder, ch, "_reference_spot.tif"), dc.reference, NULL);
    log_line("..channel %s: found %d dense regions, %d decomposed spots (from %d)", ch, dc.regions.n, dc.spots.n, spots.n);
    decomposition_free(&dc);
}
/* the shift between the DIC image and the spots of all channels (z, y, x); moves the cell masks and the DIC image.
   moved (may be NULL) receives the moved cell masks */
static void align_spots(const Config *c, Image *im, Table spots, Arr *moved) {
    const char *folder = im->folder;
    char *masks_file = in(folder, "DIC_masks_pp.tif");
    report(im->stem, "aligning masks to the spots");
    double tic = now();
    log_line("aligning DIC / cell masks to detected spots");
    /* "alignment_masks" in the config block "spots": which cells the shift is found with (the cleaned-up masks are what is moved)
       "with_edge_cells" (default): the cleaned-up cells and those at the image edge that "remove_edge_cells" took out; the same
                                    as Python buddy when "remove_edge_cells" is false
       "cleaned": the cleaned-up cells only, as Python buddy 0.6.0;  "all": every cell Omnipose found */
    const char *which = json_text(json_get(c->flat, "alignment_masks"), "with_edge_cells");
    const char *shift_masks = NULL;
    if (str_eq(which, "all")) shift_masks = in(folder, "DIC_masks.tif");
    else if (str_eq(which, "with_edge_cells")) {
        shift_masks = in(folder, EDGE_CELLS_FILE);
        if (!file_exists(shift_masks)) {
            shift_masks = NULL;
            const Json *removed = json_get(json_get(json_get(im->meta, "segmentation"), "postprocess"), "remove_edge_cells");
            if (json_true(removed, false)) log_line("..%s is missing (segmented by an older version): the shift is found without the edge cells; "
                                                    "run step 2 again to include them", EDGE_CELLS_FILE);
        }
    } else if (!str_eq(which, "cleaned")) fail("config: \"alignment_masks\" is \"%s\", it has to be \"with_edge_cells\", \"cleaned\" or \"all\"", which);
    AlignFiles files = { masks_file, in(folder, "DIC.tif"), in(folder, "aligned_DIC_masks.tif"), in(folder, "aligned_DIC.tif"), in(folder, CORRECTED_CELLS), shift_masks };
    Alignment previous, record;
    bool had = alignment_from(json_get(im->results, "alignment"), &previous);
    AlignSettings as = align_defaults();
    Arr aligned_masks = {0}, aligned_dic = {0};
    if (align_image(&files, spots, had ? &previous : NULL, true, &as, &record, &aligned_masks, &aligned_dic)) {
        json_set(im->results, "alignment", alignment_json(&record));
        PREVIEW(preview_shift(im->stem, record.mask_shift[0], record.mask_shift[1], record.target_h, record.target_w));
        json_set(json_get(im->results, "alignment"), "shift_masks", json_str(!shift_masks ? "pp" : str_eq(which, "all") ? "all" : "pp+edge"));
    } else log_line("..no spots or no cell masks: nothing aligned");
    if (moved) *moved = aligned_masks; else arr_free(&aligned_masks);
    arr_free(&aligned_dic);
    set_time(im, "align", now() - tic);
}
static void spots_finish(const Config *c, Image *im) {
    const char *folder = im->folder;
    char *corrected = in(folder, "corrected"), *nuclei_file = in(folder, "DAPI_masks.tif");
    make_dirs(corrected);
    char *corrected_nuclei = in(folder, CORRECTED_NUCLEI);
    if (!file_exists(corrected_nuclei) && file_exists(nuclei_file)) file_copy(nuclei_file, corrected_nuclei);
    json_set(im->time, "processing_mode", json_str("serial"));
    image_record(im, c, STEP_SPOTS);
    image_save(im, "spots");
}

/* spots_image with Glint. The network needs all spot channels at once, and its cut is set by the candidates inside the
   cells: first inside the grown cell masks (they are not aligned yet), for the alignment; then, without running the
   network again, inside the aligned masks. Candidates above the cut next to the cells are kept too, so that a cell
   drawn by hand later finds its spots. */
static void spots_image_glint(const Config *c, Image *im, const SpotSettings *settings, int py, int px, const double patch[2]) {
    enum { GROW = 10, SEARCH = 64, MOST = 8 };                /* px: "mask_dilate_px" and "search_margin_px" of the Python package */
    const char *folder = im->folder;
    StrList channels = fluorescence_channels(c);
    if (channels.n > MOST) fail("Glint: at most %d spot channels", MOST);
    if (settings->scale[0] != 200 || settings->scale[1] != 65 || settings->scale[2] != 65)
        log_line("..Glint was trained on voxels of 200 x 65 x 65 nm; these are %g x %g x %g nm and are not resampled", settings->scale[0], settings->scale[1], settings->scale[2]);
    Arr stack[MOST], norm[MOST];
    Json *result[MOST];
    double tic = now(), t_focus = 0, t_prepare = 0;
    for (int k = 0; k < channels.n; k++) {
        const char *ch = channels.v[k];
        Json *r = result[k] = json_dict();
        json_set(im->results, ch, r);
        json_set(r, "colormap", json_copy(json_get(json_get(c->channels, ch), "colormap")));
        stack[k] = read_u16(in2(folder, ch, ".tif"));
        report(im->stem, str_fmt("finding the in-focus slices (%s)", ch));
        PREVIEW(preview_file(im->stem, ch, json_text(json_get(json_get(c->channels, ch), "colormap"), "gray"), in2(in(folder, "projections"), ch, "_max.tif")));
        double t = now();
        Focus f = find_focus(stack[k], py, px, (int)patch[0], (int)patch[1]);
        focus_record(r, ch, &f);
        focus_free(&f);
        t_focus += now() - t; t = now();
        report(im->stem, str_fmt("Glint: preparing %s", ch));
        norm[k] = glint_normalise(stack[k]);
        t_prepare += now() - t;
    }
    int d = stack[0].d, h = stack[0].h, w = stack[0].w;
    char *edge_file = in(folder, EDGE_CELLS_FILE);
    Arr cells = tiff_read(in(folder, "DIC_masks_pp.tif")), all_cells = file_exists(edge_file) ? tiff_read(edge_file) : cells;
    u8 *grown = glint_grow(&cells, h, w, GROW), *near = glint_grow(&all_cells, h, w, GROW + SEARCH);
    GlintPeaks found[MOST];
    Arr space = {0};
    struct { i64 *v; int n, cap; } all = {0};
    for (int k = 0; k < channels.n; k++) {
        report(im->stem, str_fmt("Glint: detecting spots (%s)", channels.v[k]));
        found[k] = glint_candidates(M.glint, norm, channels.n, k, near, &space);
        double cut = glint_valley(&found[k], grown, h, w, NULL);
        for (int i = 0; i < found[k].n; i++) {
            const GlintPeak *p = &found[k].v[i];
            if (p->score < cut || !grown[(size_t)p->vy * (size_t)w + (size_t)p->vx]) continue;
            PUSH(all, round_even(p->z)); PUSH(all, CLAMP(round_even(p->y), 0, h - 1)); PUSH(all, CLAMP(round_even(p->x), 0, w - 1));
        }
    }
    arr_free(&space);
    glint_rest();
    double t_network = now() - tic - t_focus - t_prepare;
    log_line("..Glint: %.1f s for the in-focus slices, %.1f s to prepare the channels, %.1f s for the network (%s)", t_focus, t_prepare, t_network,
             found[0].tiles_card ? "graphics card" : "processor");
    if (found[0].tiles_card) log_line("....seconds: %s", glint_card_times(M.glint, t_network));
    for (int k = 0; k < channels.n; k++) arr_free(&norm[k]);
    set_time(im, "03-detect-spots", now() - tic);

    Arr moved = {0};
    align_spots(c, im, (Table){ all.v, all.n / 3, 3 }, &moved);
    mem_free(all.v);
    u8 *inside = moved.p ? glint_grow(&moved, h, w, 0) : grown;

    double t_filter = 0, t_decompose = 0;
    for (int k = 0; k < channels.n; k++) {
        const char *ch = channels.v[k];
        Json *r = result[k];
        int candidates;
        double cut = glint_valley(&found[k], inside, h, w, &candidates);
        bool no_valley = cut == GLINT_NO_VALLEY;
        Table at = glint_spots(&found[k], cut, d, h, w);
        tic = now();
        report(im->stem, str_fmt("background filter (%s)", ch));                 /* only for the pictures and the table */
        Arr filtered = remove_background(stack[k], settings->sigma);
        Table spots = { NEW(i64, (size_t)at.n * 5 + 1), at.n, 5 };
        for (int i = 0; i < at.n; i++) {
            const i64 *p = at.v + (size_t)i * 3;
            i64 *o = spots.v + (size_t)i * 5;
            size_t q = ((size_t)p[0] * (size_t)h + (size_t)p[1]) * (size_t)w + (size_t)p[2];
            o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = ((u16 *)stack[k].p)[q]; o[4] = ((u16 *)filtered.p)[q];
        }
        save_filtered(folder, ch, filtered, 0, filtered.d);
        arr_free(&filtered);
        json_set(r, "filter_backend", json_str(spots_on_card() ? "gpu (C, CUDA)" : "cpu (C)"));
        json_set(r, "threshold", json_null());
        json_set(r, "detection_backend", json_str(found[k].tiles_card ? "Glint, gpu (C, CUDA)" : "Glint, cpu (C)"));
        Json *g = json_dict();
        json_set(g, "network", json_str(path_name(M.glint_file)));
        json_set(g, "cut", json_float(cut));
        json_set(g, "no_valley", json_bool(no_valley));
        json_set(g, "candidates_in_cells", json_int(candidates));
        json_set(r, "glint", g);
        npy_write(in2(folder, ch, "_spots.npy"), spots);
        write_spots_csv(in2(folder, ch, "_spots.csv"), spots);
        PREVIEW(preview_spots(im->stem, ch, spots.v, spots.n, 5, h, w));
        json_set(r, "nr_spots", json_int(spots.n));
        log_line("..channel %s: Glint found %d spots, cut %.3f (set by the image), %d of %d tiles with cells", ch, spots.n, cut, found[k].tiles_run, found[k].tiles);
        if (no_valley) log_line("..channel %s: WARNING - Glint found no clear gap between spots and background in this image, so it kept almost nothing; look at this channel by eye", ch);
        t_filter += now() - tic;
        tic = now();
        decompose_channel(im, ch, stack[k], spots, settings, r);
        t_decompose += now() - tic;
        arr_free(&stack[k]); mem_free(found[k].v); mem_free(spots.v); mem_free(at.v);
    }
    set_time(im, "03-detect-spots", json_num(json_get(im->time, "03-detect-spots"), 0) + t_filter);
    set_time(im, "04-decompose-spots", t_decompose);
    spots_finish(c, im);
}
/* the same, with the stack written in the background: `filtered` belongs to the writer from here on (saving_wait) */
static Saving *save_filtered_start(const char *folder, const char *ch, Arr filtered, int first, int last) {
    size_t plane = (size_t)filtered.h * (size_t)filtered.w * sizeof(u16);
    Arr selected = { U16, last - first, filtered.h, filtered.w, arr_plane(filtered, first) };
    char *name = str_fmt("%s_filtered", ch);
    if (selected.d > 0) save_max(folder, name, selected);
    memset(filtered.p, 0, plane * (size_t)first);
    memset(arr_plane(filtered, last), 0, plane * (size_t)(filtered.d - last));
    return saving_start(in2(folder, ch, "_filtered.tif"), filtered);
}

/* The dense regions of a channel are worked out by a thread of their own while the next channel is read, filtered
   and searched for spots: that part waits for the graphics card and the disk much of the time. The thread owns the
   stack, the spots and the names; what it finds goes to the files of the channel only. */
typedef struct {
    Arr stack; Table spots; SpotSettings s;
    char *ch, *file_spots, *file_regions, *file_reference;
    double seconds;
    volatile int done;
    char error[2048];
} Dense;
static void dense_thread(void *arg)
{
    Dense *j = arg;
    Guard g;
    double tic = now();
    if (TRY(&g)) {
        Decomposition dc = decompose_spots(j->stack, j->spots, &j->s, false);
        npy_write(j->file_spots, dc.spots);
        npy_write(j->file_regions, dc.regions);
        tiff_write(j->file_reference, dc.reference, NULL);
        log_line("..channel %s: found %d dense regions, %d decomposed spots (from %d)", j->ch, dc.regions.n, dc.spots.n, j->spots.n);
        log_line("....seconds: dense regions %.1f (%s)", now() - tic, j->ch);
        decomposition_free(&dc);
        guard_ok(&g);
    } else memcpy(j->error, g.message, sizeof j->error);
    mem_free(j->stack.p); mem_free(j->spots.v);
    mem_free(j->ch); mem_free(j->file_spots); mem_free(j->file_regions); mem_free(j->file_reference);
    j->seconds = now() - tic;
    j->done = 1;
}
/* What the thread will need, still memory of the step. The spots are copied. */
static Dense *dense_prepare(const char *folder, const char *ch, Arr stack, Table spots, const SpotSettings *s)
{
    Dense *j = calloc(1, sizeof *j);                          /* not memory of a TRY block: it outlives an error in the step */
    if (!j) fail("not enough memory");
    size_t n = (size_t)spots.n * (size_t)spots.cols;
    j->spots = (Table){ NEW_RAW(i64, n + 1), spots.n, spots.cols };
    if (n) memcpy(j->spots.v, spots.v, n * sizeof(i64));
    j->ch = str_dup(ch);
    j->file_spots = str_dup(in2(folder, ch, "_decomposed_spots.npy"));
    j->file_regions = str_dup(in2(folder, ch, "_dense_regions.npy"));
    j->file_reference = str_dup(in2(folder, ch, "_reference_spot.tif"));
    j->s = *s;
    j->stack = stack;
    return j;
}
/* from here on the stack, the spots and the names belong to the thread */
static void dense_start(Dense *j)
{
    if (!j) return;
    mem_disown(j->stack.p); mem_disown(j->spots.v);
    mem_disown(j->ch); mem_disown(j->file_spots); mem_disown(j->file_regions); mem_disown(j->file_reference);
    thread_start(dense_thread, j);
}
static double dense_wait(Dense *j)                            /* the seconds it took; an error of the thread ends the step here */
{
    if (!j) return 0;
    while (!j->done) sleep_ms(1);
    char text[2048];
    memcpy(text, j->error, sizeof text);
    double seconds = j->seconds;
    free(j);
    if (text[0]) fail("%s", text);
    return seconds;
}

/* spots_image: in-focus planes, background filter, detection, dense regions, alignment */
static void spots_image(const Config *c, Image *im) {
    const char *folder = im->folder;
    report(im->stem, "loading stacks + masks");
    char *masks_file = in(folder, "DIC_masks_pp.tif"), *nuclei_file = in(folder, "DAPI_masks.tif");
    need(masks_file, STEP_OF_FILE_2); need(nuclei_file, STEP_OF_FILE_2);
    for (int i = 0; i < c->channels->n; i++) need(in2(folder, c->channels->keys[i], ".tif"), STEP_OF_FILE_1);
    StrList channels = fluorescence_channels(c);
    SpotSettings s = spot_defaults();
    doubles(json_get(c->flat, "scale"), s.scale, 3, "scale");
    doubles(json_get(c->flat, "spot_radius"), s.spot_radius, 3, "spot_radius");
    doubles(json_get(c->flat, "sigma"), s.sigma, 3, "sigma");
    double patch[2];
    doubles(json_get(c->flat, "patch_size"), patch, 2, "patch_size");
    const Json *dec = json_get(c->flat, "decomposition");
    s.alpha = json_num(json_get(dec, "alpha"), 0.5); s.beta = json_num(json_get(dec, "beta"), 2); s.gamma = json_num(json_get(dec, "gamma"), 1);

    Arr mask = tiff_read(masks_file);
    int py, px;
    log_line("finding focus");
    densest_patch(mask, (int)patch[0], (int)patch[1], &py, &px);
    if (engine_preview) {
        PREVIEW(preview_file(im->stem, "DIC", "gray", in(folder, "DIC.tif")));
        i32 *cells = labels_from(mask);
        PREVIEW(preview_masks(PREVIEW_CELLS, im->stem, cells, NULL, mask.h, mask.w, -1));
        mem_free(cells);
    }
    arr_free(&mask);
    if (uses_glint(c)) { spots_image_glint(c, im, &s, py, px, patch); return; }

    /* one channel after the other; the times are added up per stage as Python reports them */
    double t_detect = 0, t_decompose = 0;
    struct { i64 *v; int n, cap; } all = {0};                 /* z, y, x of the spots of all channels, for the alignment */
    Dense *dense = NULL, *waiting = NULL;                     /* dense regions: running, and prepared for the next start */
    Saving *saved = NULL;
    for (int k = 0; k < channels.n; k++) {
        const char *ch = channels.v[k];
        const Json *cfg_ch = json_get(c->channels, ch);
        Json *r = json_dict();
        json_set(im->results, ch, r);
        json_set(r, "colormap", json_copy(json_get(cfg_ch, "colormap")));
        double tic_read = now();
        Arr stack = read_u16(in2(folder, ch, ".tif"));
        double t_read = now() - tic_read;
        double tic = now();
        PREVIEW(preview_file(im->stem, ch, json_text(json_get(cfg_ch, "colormap"), "gray"), in2(in(folder, "projections"), ch, "_max.tif")));
        report(im->stem, str_fmt("finding the in-focus slices (%s)", ch));
        Focus f = find_focus(stack, py, px, (int)patch[0], (int)patch[1]);
        focus_record(r, ch, &f);
        /* The dense regions of the channel before start now: reading and the focus need all cores themselves, the
           filters that follow wait for the graphics card much of the time. Two stacks are in memory at most. */
        dense_start(waiting);
        dense = waiting; waiting = NULL;

        report(im->stem, str_fmt("background filter (%s)", ch));
        double t_focus = now() - tic, tic2 = now();
        Arr filtered = remove_background(stack, s.sigma);
        double t_background = now() - tic2;
        json_set(r, "filter_backend", json_str(spots_on_card() ? "gpu (C, CUDA)" : "cpu (C)"));

        report(im->stem, str_fmt("detecting spots (%s)", ch));
        const Json *thr = json_get(cfg_ch, "threshold");
        s.threshold = json_is_null(thr) ? NAN : thr->num;
        Detection d = detect_spots(stack, filtered, f.ifx_1, f.ifx_2, &s, false);
        tic2 = now();
        json_set(r, "threshold", json_is_null(thr) ? (isnan(d.threshold) ? json_null() : json_float(d.threshold)) : json_copy(thr));
        json_set(r, "detection_backend", json_str(spots_on_card() ? "gpu (C, CUDA) + cpu (C)" : "cpu (C)"));
        Saving *saving = save_filtered_start(folder, ch, filtered, f.ifx_1, f.ifx_2);
        npy_write(in2(folder, ch, "_spots.npy"), d.spots);
        write_spots_csv(in2(folder, ch, "_spots.csv"), d.spots);
        json_set(r, "nr_spots", json_int(d.spots.n));
        Buf thr_text = {0};
        json_python(&thr_text, json_get(r, "threshold"));
        log_line("..channel %s: found %d spots, threshold=%s", ch, d.spots.n, thr_text.v);
        log_line("....seconds: reading %.1f, focus %.1f, background filter %.1f, LoG filter %.1f, local maxima %.1f, threshold and spots %.1f, saving %.1f",
                 t_read, t_focus, t_background, spot_seconds[0], spot_seconds[1], spot_seconds[2], now() - tic2);
        PREVIEW(preview_spots(im->stem, ch, d.spots.v, d.spots.n, d.spots.cols, stack.h, stack.w));
        for (int i = 0; i < d.spots.n; i++) for (int q = 0; q < 3; q++) PUSH(all, d.spots.v[(size_t)i * (size_t)d.spots.cols + (size_t)q]);
        t_detect += now() - tic;

        report(im->stem, str_fmt("decomposing dense spots (%s)", ch));
        json_set(r, "decomposition_backend", json_str("cpu (C)"));
        t_decompose += dense_wait(dense); dense = NULL;       /* of the channel before: an error there ends the step here */
        saving_wait(saved);
        saved = saving;
        waiting = dense_prepare(folder, ch, stack, d.spots, &s);
        detection_free(&d);
        focus_free(&f);
    }
    dense_start(waiting);                                     /* the last channel: beside the alignment */
    dense = waiting;
    set_time(im, "03-detect-spots", t_detect);
    set_time(im, "04-decompose-spots", t_decompose);

    align_spots(c, im, (Table){ all.v, all.n / 3, 3 }, NULL);
    mem_free(all.v);
    set_time(im, "04-decompose-spots", t_decompose + dense_wait(dense));
    saving_wait(saved);
    spots_finish(c, im);
}

static char *file_md5(const char *path) {
    size_t n;
    u8 *data = file_read(path, &n);
    char *out = mem(33);
    md5_hex(data, n, out);
    mem_free(data);
    return out;
}
/* classify_buds: the bud model on the aligned DIC image and cell masks */
static void classify_buds(const Config *c, Image *im) {
    const char *folder = im->folder;
    char *buds_file = in(folder, CORRECTED_BUDS), *cells_file = in(folder, "DIC_masks_pp.tif");
    const Json *earlier = json_get(im->results, "bud_classification");
    if (file_exists(buds_file) && !json_true(json_get(c->bud, "overwrite_manual_corrections"), false)) {
        char *sum = file_md5(buds_file);
        if (!str_eq(sum, json_text(json_get(earlier, "bud_mask_md5"), ""))) {
            log_line("..corrected/bud_corrected_masks.tif was made or edited by hand - not overwritten (set \"overwrite_manual_corrections\": true to replace it)");
            return;
        }
    }
    log_line("classifying buds (model: %s)", M.bud.name);
    Alignment al;
    if (!alignment_from(json_get(im->results, "alignment"), &al)) {
        log_line("..no alignment found - run step 3 (spots) first; skipping bud classification");
        return;
    }
    need(cells_file, STEP_OF_FILE_2);
    int h = al.target_h, w = al.target_w, dy = al.mask_shift[0], dx = al.mask_shift[1];
    Arr raw = tiff_read(cells_file), padded = pad_image(raw, h, w), moved = shift_image(padded, dy, dx);
    i32 *cells = labels_from(moved);
    /* objects without a nucleus: may be a bud (only flagged) */
    char *raw_file = in(folder, "DIC_masks.tif");
    i32 *left_out = NULL;
    if (file_exists(raw_file)) {
        Arr all = tiff_read(raw_file);
        if (all.d == 1 && raw.d == 1 && all.h == raw.h && all.w == raw.w) {
            i32 *a = labels_from(all), *b = labels_from(raw), *out = NEW_RAW(i32, (size_t)raw.h * (size_t)raw.w);
            left_out_objects(a, b, raw.h, raw.w, (int)json_num(json_get(c->flat, "min_cell_area"), 20), out);
            Arr o = labels_arr(out, raw.h, raw.w), op = pad_image(o, h, w), om = shift_image(op, dy, dx);
            left_out = labels_from(om);
            mem_free(a); mem_free(b); mem_free(out);
            arr_free(&o); arr_free(&op); arr_free(&om);
        }
        arr_free(&all);
    }
    arr_free(&raw); arr_free(&padded); arr_free(&moved);
    char *aligned_dic = in(folder, "aligned_DIC.tif"), *dic_file = in(folder, "DIC.tif");
    Arr dic_a;
    if (file_exists(aligned_dic)) dic_a = tiff_read(aligned_dic);
    else {
        need(dic_file, STEP_OF_FILE_1);
        Arr d0 = tiff_read(dic_file), d1 = pad_image(d0, h, w);
        dic_a = shift_image(d1, dy, dx);
        arr_free(&d0); arr_free(&d1);
    }
    char *dapi_file = in(folder, "DAPI.tif");
    need(dapi_file, STEP_OF_FILE_1);
    Arr dapi_a = tiff_read_max(dapi_file), ash_a = {0};
    if (M.bud.uses_ash) {
        const char *ash_channel = json_text(json_get(c->bud, "ash_channel"), "ASH1CLB2");
        char *ash_file = in2(folder, ash_channel, ".tif");
        need(ash_file, STEP_OF_FILE_1);
        ash_a = tiff_read_max(ash_file);
    }
    float *dic = as_float(dic_a), *dapi = as_float(dapi_a), *ash = ash_a.p ? as_float(ash_a) : NULL;
    BudResult r = buds_classify(&M.bud, dic, dic_a.h, dic_a.w, dapi, dapi_a.h, dapi_a.w, ash, ash_a.h, ash_a.w, cells, left_out, h, w);
    PREVIEW(preview_masks(PREVIEW_BUDS, im->stem, r.cell_masks, r.bud_masks, r.h, r.w, r.n_pairs));
    mem_free(dic); mem_free(dapi); mem_free(ash); mem_free(cells); mem_free(left_out);
    arr_free(&dic_a); arr_free(&dapi_a); arr_free(&ash_a);

    make_dirs(in(folder, "corrected"));
    Arr merged = labels_arr(r.cell_masks, r.h, r.w), merged16 = arr_to(merged, U16), buds = arr_new(U8, 1, r.h, r.w);
    memcpy(buds.p, r.bud_masks, (size_t)r.h * (size_t)r.w);
    tiff_write(in(folder, CORRECTED_CELLS), merged16, NULL);
    tiff_write(buds_file, buds, NULL);
    arr_free(&merged); arr_free(&merged16); arr_free(&buds);
    buds_write_csv(&r, in(folder, "bud_flags.csv"), in(folder, "bud_pairs.csv"), in(folder, "bud_model_cells.csv"));
    Json *j = json_dict(), *light = json_dict();
    json_set(j, "model", json_str(M.bud.name));
    json_set(j, "cut_off", json_float(M.bud.cut_off));
    json_set(j, "snap", json_bool(M.bud.snap));
    json_set(j, "device", json_str(cuda_on() ? "cuda" : "cpu"));
    json_set(j, "dic_rotation_k", json_int(r.rotation));
    json_set(j, "dic_rotation_fixed", json_bool(M.bud.dic_rotation >= 0));
    json_set(light, "angle", json_float(r.light_angle));
    json_set(light, "consistency", json_float(r.light_consistency));
    json_set(light, "n_cells", json_int(r.light_cells));
    json_set(j, "dic_light", light);
    json_set(j, "n_cells", json_int(r.n_cells));
    json_set(j, "n_pairs", json_int(r.n_pairs));
    json_set(j, "n_flags", json_int(r.n_flags));
    json_set(j, "bud_mask_md5", json_str(file_md5(buds_file)));
    json_set(im->results, "bud_classification", j);
    log_line("..%d mother-bud pairs, %d cells flagged for checking", r.n_pairs, r.n_flags);
    buds_free(&r);
}
/* buds_and_counts (record = true) and reassign_image (record = false) */
static void counts_image(const Config *c, Image *im, bool with_buds, bool record) {
    StrList channels = fluorescence_channels(c);
    if (with_buds && json_true(json_get(c->bud, "enabled"), false)) {
        report(im->stem, "bud model");
        double tic = now();
        classify_buds(c, im);
        set_time(im, "bud-classification", now() - tic);
    }
    report(im->stem, "counting spots per cell");
    double tic = now();
    log_line("assign spots");
    need(in(im->folder, CORRECTED_CELLS), STEP_OF_FILE_3);
    need(in(im->folder, CORRECTED_NUCLEI), STEP_OF_FILE_3);
    for (int i = 0; i < channels.n; i++) {
        need(in2(im->folder, channels.v[i], "_spots.npy"), STEP_OF_FILE_3);
        need(in2(im->folder, channels.v[i], "_dense_regions.npy"), STEP_OF_FILE_3);
    }
    step_count(c, im->folder, &channels, im->results);
    set_time(im, "05-assign-spots", now() - tic);
    if (record) image_record(im, c, STEP_SPOTS);
    image_save(im, "spots");
}

/* ====================================================================================================== step 1 */
static void read_image(const Config *c, const EngineImage *e) {
    Image im = {0};
    Json *meta = json_dict();
    json_set(meta, "vsi_file", json_str(e->source));
    json_set(meta, "cell_file", json_str(e->dic));
    json_set(meta, "stem", json_str(e->stem));
    bool made = !dir_exists(e->folder);
    make_dirs(e->folder);
    log_line("%s output dir %s", made ? "created" : "found", e->folder);
    image_init(&im, e->folder, meta);
    json_set(meta, "parameters", json_copy(c->flat));
    double tic = now();
    report(im.stem, "reading the microscope files");
    ReadResult r = step_read(c, e->source, e->dic, im.folder);
    for (int i = 0; i < r.channels.n; i++)
        if (!str_eq(r.channels.v[i], "DAPI")) json_set(im.results, r.channels.v[i], json_dict());
    if (r.dic_from_stack) json_set(meta, "cell_file", json_null());
    if (engine_preview) {
        PREVIEW(preview_file(im.stem, "DIC", "gray", in(im.folder, "DIC.tif")));
        for (int i = 0; i < c->channels->n; i++) {
            const char *ch = c->channels->keys[i];
            PREVIEW(preview_file(im.stem, ch, json_text(json_get(json_get(c->channels, ch), "colormap"), "gray"), in2(in(im.folder, "projections"), ch, "_max.tif")));
        }
    }
    log_line("..%d channel(s), %d x %d x %d", r.channels.n, r.planes, r.height, r.width);
    set_time(&im, "01-configure", now() - tic);
    json_set(im.time, "processing_mode", json_str("serial"));
    image_record(&im, c, STEP_READ);
    image_save(&im, "configure");
}

/* ================================================================================================ the image loop */
static const char *hint(const char *message, EngineStep step) {
    if (strstr(message, "out of memory") || strstr(message, "not enough memory"))
        return step == STEP_SEGMENT ? "Set \"tile\": true in the \"segmentation\" block of the config file (Omnipose on tiles), or close other programs."
                                    : "Close other programs, or images that are open in the window.";
    if (strstr(message, "is missing: it is written by")) return "Run the step that writes this file first (the steps skip images they already did).";
    return "";
}
/* moves the corrected masks of an image that is segmented again aside (which_images.select_images) */
static void move_corrections_aside(const char *folder, const char *stamp) {
    char *corrected = in(folder, "corrected");
    if (!dir_exists(corrected)) return;
    StrList inside = dir_list(corrected);
    if (!inside.n) return;
    char *name = str_fmt("corrected_replaced_%s", stamp), *aside = in(folder, name);
    if (file_rename(corrected, aside)) log_line("  moved %s/corrected -> %s", path_name(folder), name);
    else log_line("  could not move %s aside (is a file in it open in another program?)", corrected);
}

static int run_step(const PipelineRun *run) {
    EngineStep step = run->step;
    char text[1024];
    double started = now();
    log_line("found cfg file %s", run->cfg_file);
    Json *cfg = engine_load_config(run->cfg_file, run->inputdir, run->outputdir);
    Config c = engine_validate(cfg);
    if (!log_file_open() && c.outputdir && *c.outputdir) { make_dirs(c.outputdir); log_to_file(path_join(c.outputdir, "buddy_log.txt")); }
    StrList todo = {0};
    EnginePlan plan = engine_plan_todo(run->cfg_file, c.inputdir, c.outputdir, step, run->overwrite, &todo);
    log_line("%s", plan.text);
    if (plan.n_changed) log_line(run->overwrite ? "  -> overwriting %d image(s)" : "  -> skipping them (to overwrite: answer yes, or set \"if_already_processed\": \"overwrite\")", plan.n_changed);
    log_line("  processing %d image(s)", todo.n);
    R.total = todo.n;
    if (!todo.n) {
        snprintf(text, sizeof text, "%s: nothing to do", STEP_TITLE[step]);
        log_line("%s", text);
        emit(ENGINE_FINISHED, -1, text);
        return 0;
    }
    snprintf(text, sizeof text, "%s: %d image(s)", STEP_LABEL[step], todo.n);
    emit(ENGINE_STATUS, -1, text);

    EngineImages images = {0};
    Estimate est = { { { todo.n, 0, 0, 0 }, { 0, 0, 0, 0 } }, 1, todo.n, 0, 0 };
    if (step == STEP_READ) {
        static const char *const keys[] = { "01-configure" };
        images = engine_list_images(run->cfg_file, c.inputdir, c.outputdir);
        est.phase[0].prior = prior_seconds(c.outputdir, keys, 1);
        if (est.phase[0].prior <= 0) est.phase[0].prior = 35;
    } else if (step == STEP_SEGMENT) {
        static const char *const keys[] = { "02-segment-cells", "02-segment-dapi", "02-segment-pp" };
        est.phase[0].prior = prior_seconds(c.outputdir, keys, 3);
        if (est.phase[0].prior <= 0) est.phase[0].prior = 50;
        char stamp[32];
        time_stamp(stamp, "%Y%m%d-%H%M%S");
        for (int i = 0; i < todo.n; i++) move_corrections_aside(todo.v[i], stamp);
        gpu_setup(&c);
        snprintf(text, sizeof text, "Segment: loading the Omnipose models (%s)", M.gpu ? "GPU" : "CPU");
        emit(ENGINE_WAITING, -1, text);
        load_omnipose(&c);
    } else if (step == STEP_SPOTS) {
        static const char *const a[] = { "03-detect-spots", "04-decompose-spots", "align" }, *const b[] = { "bud-classification", "05-assign-spots" };
        if (uses_glint(&c)) load_glint(&c);
        est.phases = 2; est.total = 2 * todo.n;
        est.phase[1].left = todo.n;
        est.phase[0].prior = prior_seconds(c.outputdir, a, 3);
        est.phase[1].prior = prior_seconds(c.outputdir, b, 2);
        if (est.phase[0].prior <= 0) est.phase[0].prior = 80;
        if (est.phase[1].prior <= 0) est.phase[1].prior = 20;
        bool card = json_true(json_get(c.flat, "gpu_spot_detection"), false) && cuda_start();
        spots_use_card(card);
        glint_use_card(card);
        if (card) log_line("spot filters (background, LoG) and local maxima run on the graphics card: %s; the rest of the spot steps on the processor", cuda_name());
        else log_line("spot detection and decomposition run on the processor%s", json_true(json_get(c.flat, "gpu_spot_detection"), false) ? " (gpu_spot_detection is true, but no NVIDIA graphics card can be used)" : "");
        if (json_true(json_get(c.bud, "enabled"), false)) {
            gpu_setup(&c);
            emit(ENGINE_WAITING, -1, "Spots: loading the bud model");
            load_bud_model(&c);
        } else log_line("automatic bud classification is off (\"bud_classification\" -> \"enabled\": false)");
    } else {
        static const char *const keys[] = { "05-assign-spots" };
        est.phase[0].prior = prior_seconds(c.outputdir, keys, 1);
        if (est.phase[0].prior <= 0) est.phase[0].prior = 15;
    }
    est.last = now();
    R.total = est.total;
    progress(&est, STEP_LABEL[step]);

    int done = 0, failed = 0;
    for (int i = 0; i < todo.n && !R.stop; i++) {
        const char *folder = todo.v[i];
        Guard g;
        volatile int phase = 0;
        PREVIEW(preview_image(path_name(folder)));
        if (TRY(&g)) {
            if (step == STEP_READ) {
                const EngineImage *e = NULL;
                for (int k = 0; k < images.n; k++) if (images.v[k].source && str_eq(images.v[k].folder, folder)) e = &images.v[k];
                if (!e) fail("no microscope file for %s", folder);
                read_image(&c, e);
            } else if (step == STEP_SEGMENT) segment_image(&c, folder);
            else if (step == STEP_SPOTS) {
                Image im = image_load(folder);
                spots_image(&c, &im);
                estimate_done(&est, 0);
                phase = 1;
                progress(&est, STEP_LABEL[step]);
                counts_image(&c, &im, true, true);
            } else {
                Image im = image_load(folder);
                counts_image(&c, &im, false, false);
            }
            guard_ok(&g);
            done++;
            log_line("..%s done (%d of %d)", path_name(folder), done + failed, todo.n);
            if (engine_preview) log_line("....seconds: pictures for the live view %.2f", preview_seconds);
            preview_seconds = 0;
        } else {
            if (cancel_requested) fail("stopped");
            failed++;
            R.failed = failed;
            const char *h = hint(g.message, step);
            log_line("step %d (%s) of image %s failed: %s%s%s", step == STEP_REASSIGN ? 5 : (int)step + 1, STEP_LABEL[step], path_name(folder), g.message, *h ? "\n  -> " : "", h);
            snprintf(text, sizeof text, "%s: %.200s failed: %.700s", STEP_LABEL[step], path_name(folder), g.message);
            emit(ENGINE_STATUS, -1, text);
            if (step == STEP_SPOTS && phase == 0) { estimate_done(&est, 0); }       /* keeps the count of the bar right */
        }
        estimate_done(&est, est.phases - 1);
        progress(&est, STEP_LABEL[step]);
    }
    char t[32];
    format_seconds(t, now() - started);
    Buf b = {0};
    buf_fmt(&b, "%s: %d of %d image(s) done in %s", STEP_TITLE[step], done, todo.n, t);
    if (failed) buf_fmt(&b, ", %d failed (see the log)", failed);
    if (R.stop && done + failed < todo.n) buf_str(&b, " - stopped");
    log_line("%s", b.v);
    R.done = est.done; R.failed = failed;
    emit(ENGINE_FINISHED, -1, b.v);
    return failed;
}

int pipeline_run(const PipelineRun *run) {
    memset(&R, 0, sizeof R);
    R.notify = run->notify; R.user = run->user; R.step = run->step;
    Guard g;
    volatile int failed = -1;
    if (TRY(&g)) {
        failed = run_step(run);
        guard_ok(&g);
    } else {
        char text[2200];
        snprintf(text, sizeof text, "%s", g.message);
        log_line("%s stopped: %s", STEP_TITLE[run->step], text);
        R.failed = -1;
        emit(ENGINE_FINISHED, -1, text);
    }
    return failed;
}
void pipeline_stop_after_image(void) { R.stop = 1; }
