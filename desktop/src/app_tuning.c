/* app_tuning.c - the "Spot tuning" panel: Read image | Filter | Detect | Threshold | Decompose (the magicgui widgets of
   the plugin's _widget.py). Every stage runs in the background through engine.h and shows its result as layers; the
   values that worked can be written to the config file. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "stage.h"
#include "imgproc.h"

typedef struct {
    char channel[48];
    double threshold, scale[3], radius[3];      /* what the spots of a channel were detected with */
    const void *log;                            /* the LoG image that `above` was made from */
    u32 *above;                                 /* above[t]: how many spots there are above threshold t (COUNT_FROM..65535) */
    Peak *peak; int peaks;                      /* those spots, the brightest first */
    Peak *glint; int candidates; double cut;    /* idem of Glint: all candidates with their score, and the cut it set */
} Meta;
static struct {
    char vsi[2048], dic[2048], status[900];
    bool bad, started;
    int image, points;                          /* the chosen layers (index in the lists below) */
    int detector;                               /* Detect: 0 = threshold, 1 = Glint */
    double sigma_z, sigma_yx, threshold, scale_z, scale_yx, radius_z, radius_yx, threshold2, alpha, beta, gamma;
    Meta meta[24];
    int metas;
    const char *names[64];
    Layer *layers[64];
    int count;
} N;

static void set_status(bool bad, const char *fmt, ...) PRINTF(2, 3);
static void set_status(bool bad, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(N.status, sizeof N.status, fmt, a);
    va_end(a);
    N.bad = bad;
    ui_refresh();
}
static void start_once(void) {
    if (N.started) return;
    N.started = true;
    N.sigma_z = 0.75; N.sigma_yx = 2.3; N.threshold = 50; N.scale_z = 200; N.scale_yx = 65; N.radius_z = 800; N.radius_yx = 120;
    N.threshold2 = 50; N.alpha = 0.5; N.beta = 2; N.gamma = 1;
    snprintf(N.status, sizeof N.status, "Read one image, then filter, detect, threshold and decompose it.");
}
static const char *channel_of(const Layer *l) { return *l->channel ? l->channel : l->name; }
static Meta *meta_of(const char *channel) {
    for (int i = 0; i < N.metas; i++) if (str_eq(N.meta[i].channel, channel)) return &N.meta[i];
    if (N.metas == COUNT(N.meta)) return &N.meta[0];
    Meta *m = &N.meta[N.metas++];
    memset(m, 0, sizeof *m);
    snprintf(m->channel, sizeof m->channel, "%s", channel);
    return m;
}
/* The number of spots for every threshold at once, so that it follows the slider without any computing. Exactly what
   Run finds: one spot per connected (26 neighbours) group of maxima above the threshold. Two groups become one at the
   threshold where the pixels that join them come in: so n = maxima above t - joins above t. */
typedef struct { int a, b; u16 v; } Join;
enum { COUNT_FROM = 4 };                                    /* below this there is only noise: millions of maxima, no use counting them */
static int root_of(int *up, int i) { while (up[i] != i) { up[i] = up[up[i]]; i = up[i]; } return i; }
static u32 *counts_above(Arr log, Arr maxima, Peak **peak, int *peaks) {
    if (log.type != U16 || maxima.type != U8) return NULL;
    struct { size_t *v; int n, cap; } at = {0};
    const u16 *v = log.p;
    const u8 *m = maxima.p;
    size_t n = arr_count(log), w = (size_t)log.w, plane = w * (size_t)log.h;
    u32 *above = NEW(u32, 65536 + 1);
    for (size_t i = 0; i < n; i++) if (m[i] && v[i] > COUNT_FROM) { PUSH(at, i); above[v[i] - 1]++; }        /* counts for every t < v */
    struct { Join *v; int n, cap; } join = {0};
    for (int dz = 0; dz <= 1; dz++) for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        i64 off = ((i64)dz * log.h + dy) * log.w + dx;
        if (off <= 0 || (!dz && (dy < 0 || (!dy && dx <= 0)))) continue;                         /* each pair once */
        for (int i = 0, k = 0; i < at.n; i++) {                                                 /* the list is in order: both ends only move on */
            size_t to = at.v[i] + (size_t)off;
            while (k < at.n && at.v[k] < to) k++;
            if (k == at.n) break;
            if (at.v[k] != to) continue;
            i64 y = (i64)(at.v[i] % plane / w) + dy, x = (i64)(at.v[i] % w) + dx;
            if (y < 0 || y >= log.h || x < 0 || x >= log.w) continue;
            Join q = { i, k, MIN(v[at.v[i]], v[to]) };
            PUSH(join, q);
        }
    }
    /* the brightest first */
    int *place = NEW(int, 65536 + 1), *order = NEW_RAW(int, join.n + 1);
    for (int i = 0; i < join.n; i++) place[65535 - join.v[i].v + 1]++;
    for (int i = 0; i < 65536; i++) place[i + 1] += place[i];
    for (int i = 0; i < join.n; i++) order[place[65535 - join.v[i].v]++] = i;
    int *up = NEW_RAW(int, at.n + 1);
    for (int i = 0; i < at.n; i++) up[i] = i;
    for (int i = 0; i < join.n; i++) {
        const Join *q = &join.v[order[i]];
        int a = root_of(up, q->a), b = root_of(up, q->b);
        if (a != b) { up[a] = b; above[q->v - 1]--; }
    }
    /* the spots themselves, the brightest first */
    int m_roots = 0;
    memset(place, 0, sizeof(int) * 65537);
    for (int i = 0; i < at.n; i++) if (up[i] == i) { place[65535 - v[at.v[i]] + 1]++; m_roots++; }
    for (int i = 0; i < 65536; i++) place[i + 1] += place[i];
    Peak *list = NEW_RAW(Peak, m_roots + 1);
    for (int i = 0; i < at.n; i++) if (up[i] == i) {
        size_t p = at.v[i];
        list[place[65535 - v[p]]++] = (Peak){ (float)(p / plane), (float)(p % plane / w), (float)(p % w), v[p] };
    }
    *peak = list; *peaks = m_roots;
    for (int t = 65535; t > 0; t--) above[t - 1] += above[t];   /* the sums are never negative: a join comes after both its ends */
    mem_free(place); mem_free(order); mem_free(up); mem_free(join.v); mem_free(at.v);
    return above;
}
static Color channel_color(const char *channel) {
    Layer *image = viewer_find(A.viewer, channel);
    return viewer_marker_color(image && image->kind == LAYER_IMAGE ? image->cmap : viewer_colormap("cyan"), true);
}
static void live_count(Rect *col, const char *channel, double threshold, double hi, const double *scale, const double *radius) {
    Meta *m = meta_of(channel);
    char *name = str_fmt("%s LoG filtered", channel);
    Layer *lg = viewer_find(A.viewer, name);
    mem_free(name);
    if (!m->above || !lg || lg->data.p != m->log) return;
    if (scale && (scale[0] != m->scale[0] || scale[1] != m->scale[1] || radius[0] != m->radius[0] || radius[1] != m->radius[1])) return;     /* another filter: Run first */
    /* below the slider, on its scale: how many spots there are of every height */
    enum { BINS = 50 };
    double count[BINS];
    int step = (int)(hi / BINS);
    for (int i = 0; i < BINS; i++) {
        int from = i * step, to = from + step;                  /* values from..to-1 */
        count[i] = to <= COUNT_FROM + 1 ? 0 : (double)m->above[MAX(from - 1, COUNT_FROM)] - m->above[to - 1];
    }
    double way = threshold;
    bool moves = stage_level(channel, &way);
    Rect box = cut_top(col, S(52));
    cut_left(&box, S(128)); cut_right(&box, S(108));
    stage_histogram(box, "peaks", count, BINS, 0, hi, moves ? MIN(way, hi) : threshold, channel_color(channel), "spots with a LoG value of");
    if (!moves && threshold >= COUNT_FROM && threshold != m->threshold) stage_try(m->peak, m->peaks, m->threshold, threshold, channel_color(channel));
    cut_top(col, S(4));
    Rect row = cut_top(col, S(30));
    cut_left(&row, S(128));
    char t[32] = "many";
    ui_push_id(channel, 0);
    if (threshold >= COUNT_FROM) snprintf(t, sizeof t, "%d", ui_count("live count", (int)m->above[(int)CLAMP(threshold, 0, 65535)]));
    ui_pop_id();
    int w = text_width(t, FONT_BIG);
    draw_text_in(cut_left(&row, w + S(8)), t, FONT_BIG, T.text, ALIGN_LEFT);
    draw_text_in(rect(row.x, row.y + S(2), row.w, row.h), "spots above this threshold", FONT_NORMAL, T.text_dim, ALIGN_LEFT);
    if (threshold >= COUNT_FROM && threshold != m->threshold) {      /* what the dots in the image are */
        int d = (int)m->above[(int)CLAMP(threshold, 0, 65535)] - (int)m->above[(int)CLAMP(m->threshold, 0, 65535)];
        Rect why = cut_top(col, S(20));
        cut_left(&why, S(128));
        char w2[120];
        snprintf(w2, sizeof w2, d < 0 ? "%d fewer than at %g (red in the image)" : "%d more than at %g (white in the image)", abs(d), m->threshold);
        draw_disc(why.x + S(5), why.y + why.h / 2.0, 3.5 * ui_scale, d < 0 ? 0xffff3b30 : 0xffffffff);
        cut_left(&why, S(16));
        draw_text_in(why, w2, FONT_SMALL, T.text_dim, ALIGN_LEFT);
    }
    cut_top(col, S(4));
}
static void list_layers(LayerKind kind) {
    Viewer *v = A.viewer;
    N.count = 0;
    for (int i = v->layers.n - 1; i >= 0 && N.count < COUNT(N.names); i--) {
        Layer *l = v->layers.v[i];
        if (l->kind != kind || (kind == LAYER_POINTS && l->symbol == SYM_SQUARE) || (kind == LAYER_IMAGE && l->data.d < 2)) continue;
        N.layers[N.count] = l; N.names[N.count++] = l->name;
    }
}
static Layer *layer_row(Rect *col, const char *label, LayerKind kind, int *choice) {
    list_layers(kind);
    Rect r = app_field(col, label);
    *choice = CLAMP(*choice, 0, MAX(N.count - 1, 0));
    if (!N.count) { ui_label(r, kind == LAYER_IMAGE ? "(no z-stack open)" : "(no spots yet)", T.text_off); return NULL; }
    ui_combo(r, label, N.names, N.count, choice, 0);
    return N.layers[*choice];
}
static void slider_row(Rect *col, const char *label, const char *tip, double *v, double lo, double hi, double step, int decimals) {
    Rect r = app_field(col, label);
    Rect whole = rect(r.x - S(128), r.y, S(128), r.h);
    ui_push_id(label, 0);
    Rect num = cut_right(&r, S(104));
    cut_right(&r, S(4));
    ui_slider(r, "slider", v, lo, hi, 0);
    if (step >= 1) *v = (double)(i64)(*v + 0.5);
    ui_number(num, "number", v, lo, hi, step, decimals, 0);
    ui_pop_id();
    if (tip) ui_tooltip(whole, tip);
}
static bool busy(void) { return A.jobs > 0 || pipeline_running(); }

/* replaces a layer of that name (running a stage again gives the new result, not a second layer) */
static void drop_layer(const char *name) { Layer *old = viewer_find(A.viewer, name); if (old) viewer_remove(A.viewer, old); }
static Layer *spots_layer(const char *name, const char *channel, Table t, Symbol symbol, double size) {
    Viewer *v = A.viewer;
    drop_layer(name);
    Layer *l = viewer_add_points(v, name, symbol), *cells = viewer_find(v, "DIC masks");
    snprintf(l->channel, sizeof l->channel, "%s", channel);
    snprintf(l->group, sizeof l->group, "spots");
    l->opacity = 0.8; l->has_z = true; l->z_range = 3;
    Layer *image = viewer_find(v, channel);                    /* the channel's image layer has its colour */
    int cm = image && image->kind == LAYER_IMAGE ? image->cmap : viewer_colormap("cyan");
    for (int i = 0; i < t.n; i++) {
        const i64 *row = t.v + (size_t)i * (size_t)t.cols;
        bool in_cell = !cells || cells->kind != LAYER_LABELS || viewer_label_at(cells, 0, (int)row[1], (int)row[2]) != 0;
        viewer_point(l, (double)row[0], (double)row[1], (double)row[2], size, viewer_marker_color(cm, in_cell), NULL, NULL);     /* the channel's colour, duller outside the cells */
    }
    viewer_select(v, l);
    return l;
}

/* ---- Read image ---- */
/* what the window needs of a new stack is made in the background job: its range, and its projection for "max projection" */
static void projections_of(Viewer *nv) { for (int i = 0; i < nv->layers.n; i++) { Layer *l = nv->layers.v[i]; if (l->data.d > 1 && !l->proj.p) l->proj = max_project_all_cores(l->data); } }
typedef struct { char cfg[2048], vsi[2048], dic[2048]; Viewer *nv; int channels; } ReadJob;
static void read_work(void *ctx) {
    ReadJob *j = ctx;
    EngineRead r = engine_read_image(j->cfg, j->vsi, j->dic);
    Viewer *nv = j->nv = viewer_new();
    if (r.dic.p) {
        Arr dic = r.dic;
        if (dic.d != 1) dic = max_project(dic);
        Layer *l = viewer_add_image(nv, "DIC", dic, "gray");
        snprintf(l->group, sizeof l->group, "images");
        double shown[2], full[2];
        if (app_auto_contrast(l->data, "dic", NULL, shown, full)) {
            l->range_lo = full[0]; l->range_hi = full[1];
            l->lo = l->auto_lo = shown[0]; l->hi = l->auto_hi = shown[1];
        }
    }
    const char **wanted = NEW(const char *, r.n + 1), **colour = NEW(const char *, r.n + 1);
    int fish = 0;
    for (int i = 0; i < r.n; i++) if (!str_eq(r.channel[i].name, "DAPI")) wanted[fish++] = r.channel[i].colormap;
    viewer_distinct_colormaps(wanted, fish, colour);
    for (int i = r.n - 1, k = fish; i >= 0; i--) {             /* as the plugin: the first channel on top */
        const char *shown = str_eq(r.channel[i].name, "DAPI") ? r.channel[i].colormap : colour[--k];
        Layer *l = viewer_add_image(nv, r.channel[i].name, r.channel[i].stack, shown);
        snprintf(l->channel, sizeof l->channel, "%s", r.channel[i].name);
        snprintf(l->group, sizeof l->group, "raw");
        l->visible = false;
        double limits[2], full[2];
        if (app_auto_contrast(l->data, str_eq(r.channel[i].name, "DAPI") ? "dapi" : "raw", NULL, limits, full)) {
            l->range_lo = full[0]; l->range_hi = full[1];
            l->lo = l->auto_lo = limits[0]; l->hi = l->auto_hi = limits[1];
        }
    }
    projections_of(nv);
    j->channels = r.n;
}
static void read_done(void *ctx, const char *error) {
    ReadJob *j = ctx;
    if (error) { set_status(true, "%.800s", error); app_error("The image could not be read", error); free(j); return; }
    viewer_take(A.viewer, j->nv);
    A.viewer->max_proj = false;
    A.viewer->z = A.viewer->nz / 2;
    Layer *top = A.viewer->layers.n ? A.viewer->layers.v[A.viewer->layers.n - 1] : NULL;
    if (top) { top->visible = true; viewer_select(A.viewer, top); }
    A.viewer->fit = true;
    viewer_changed(A.viewer);
    stage_end();
    for (int i = 0; i < N.metas; i++) { mem_free(N.meta[i].above); mem_free(N.meta[i].peak); mem_free(N.meta[i].glint); }
    N.metas = 0;
    set_status(false, "%d channel(s) read from %s. Only the first channel is shown: tick the others in the layer list.", j->channels, path_name(j->vsi));
    plat_title("spot tuning - buddy");
    free(j);
}
static void read_start(void *ctx) {
    (void)ctx;
    ReadJob *j = calloc(1, sizeof *j);
    snprintf(j->cfg, sizeof j->cfg, "%s", A.cfg_file);
    snprintf(j->vsi, sizeof j->vsi, "%s", N.vsi);
    snprintf(j->dic, sizeof j->dic, "%s", N.dic);
    /* the settings of the config are the starting values of the other tabs */
    double v[3];
    ConfigForm *f = &A.form;
    if (f->loaded) {
        if (sscanf(f->sigma, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.sigma_z = v[0]; N.sigma_yx = v[1]; }
        if (sscanf(f->scale, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.scale_z = v[0]; N.scale_yx = v[1]; }
        if (sscanf(f->spot_radius, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.radius_z = v[0]; N.radius_yx = v[1]; }
        N.alpha = f->alpha; N.beta = f->beta; N.gamma = f->gamma;
    }
    app_job("Reading the image\xe2\x80\xa6", read_work, read_done, j);
}
static void vsi_chosen(void) {
    /* the DIC file next to it: <name>_DIC.tif, or _DIC before the number at the end */
    if (!(str_endsi(N.vsi, ".vsi") || str_endsi(N.vsi, ".tif") || str_endsi(N.vsi, ".tiff")) || N.dic[0]) return;
    char *dir = path_dir(N.vsi);
    Guard g;
    if (TRY(&g)) {
        StrList names = dir_list(dir);
        char *stem = path_stem(N.vsi);
        size_t common = 0;
        const char *best = NULL;
        for (int i = 0; i < names.n; i++) {
            if (str_eq(names.v[i], path_name(N.vsi)) || !strstr(names.v[i], "DIC") || !(str_endsi(names.v[i], ".tif") || str_endsi(names.v[i], ".tiff"))) continue;
            size_t k = 0;
            while (stem[k] && stem[k] == names.v[i][k]) k++;
            if (k > common) { common = k; best = names.v[i]; }
        }
        if (best && common >= 4) { char *p = path_join(dir, best); snprintf(N.dic, sizeof N.dic, "%s", p); }
        guard_ok(&g);
    }
}
/* an image file was dropped on the window (or given at the start): it is read into Spot tuning */
void tuning_open_file(const char *path) {
    snprintf(N.vsi, sizeof N.vsi, "%s", path);
    N.dic[0] = 0;
    vsi_chosen();
    if (!A.cfg_file[0]) {                     /* no config chosen yet: a config.json next to the image or one folder up */
        char *dir = path_dir(path), *up = path_dir(dir), *a = path_join(dir, "config.json"), *b = path_join(up, "config.json");
        if (file_exists(a)) app_set_config(a); else if (file_exists(b)) app_set_config(b);
        mem_free(dir); mem_free(up); mem_free(a); mem_free(b);
    }
    if (!busy()) app_leave_image(read_start, NULL);
}
static void read_tab(Rect *col) {
    if (app_path_row(col, "Config file", A.cfg_file, sizeof A.cfg_file, PICK_OPEN, ".json", "Choose a config file")) app_set_config(A.cfg_file);
    if (app_path_row(col, "Image file", N.vsi, sizeof N.vsi, PICK_OPEN, NULL, "Choose a microscope image (.vsi or a TIFF stack)")) vsi_chosen();
    app_path_row(col, "DIC file", N.dic, sizeof N.dic, PICK_OPEN, ".tif", "Choose the DIC image of that field");
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(130)), "Read image", busy() ? UI_DISABLED : UI_PRIMARY)) app_leave_image(read_start, NULL);
    cut_top(col, GAP);
    app_note(col, "Reads one microscope image with the channels of the config: the DIC image and one (hidden) layer per fluorescence channel, "
             "raw and not aligned. Then go through the tabs: Filter, Detect, Threshold, Decompose.", false);
}

/* ---- Filter ---- */
typedef struct { Arr in; Viewer *nv; double sigma[3]; char name[200], channel[48]; int cmap; } FilterJob;
static void filter_work(void *ctx) {
    FilterJob *j = ctx;
    Arr out = engine_filter(j->in, j->sigma);
    char *name = str_fmt("%s background filtered", j->name);
    j->nv = viewer_new();
    Layer *l = viewer_add_image(j->nv, name, out, viewer_colormaps[j->cmap]);
    snprintf(l->channel, sizeof l->channel, "%s", j->channel);
    snprintf(l->group, sizeof l->group, "filtered");
    double limits[2], full[2];
    if (app_auto_contrast(l->data, "filtered", NULL, limits, full)) {
        l->range_lo = full[0]; l->range_hi = full[1];
        l->lo = l->auto_lo = limits[0]; l->hi = l->auto_hi = limits[1];
    }
    projections_of(j->nv);
    mem_free(name);
}
static void filter_done(void *ctx, const char *error) {
    FilterJob *j = ctx;
    if (error) { set_status(true, "%.800s", error); app_error("Background filter", error); free(j); return; }
    char *name = str_fmt("%s background filtered", j->name);
    drop_layer(name);
    viewer_add_from(A.viewer, j->nv);
    viewer_select(A.viewer, viewer_find(A.viewer, name));
    Layer *raw = viewer_find(A.viewer, j->name);               /* it would lie over the result; its box in the list brings it back */
    if (raw && str_eq(raw->group, "raw")) raw->visible = false;
    viewer_wipe();
    set_status(false, "%s made (sigma %g, %g, %g).", name, j->sigma[0], j->sigma[1], j->sigma[2]);
    mem_free(name);
    free(j);
}
static void write_config(const char *what, const char *block, const char *key, Json *value) {
    Guard g;
    if (!file_exists(A.cfg_file) || dir_exists(A.cfg_file)) { set_status(true, "Choose a config file first (Read image tab)."); return; }
    if (TRY(&g)) {
        config_set_value(A.cfg_file, block, key, value);
        guard_ok(&g);
        set_status(false, "%s written to %s.", what, path_name(A.cfg_file));
        config_load(A.cfg_file, true);
    } else { set_status(true, "Not written: %.700s", g.message); app_error("The config file could not be changed", g.message); }
}
static Json *triple(double z, double yx) { double v[3] = { z, yx, yx }; return json_ints(v, 3); }
static void filter_tab(Rect *col) {
    Layer *l = layer_row(col, "img layer", LAYER_IMAGE, &N.image);
    slider_row(col, "sigma z", "Width of the background filter along z, in planes", &N.sigma_z, 0, 5, 0.05, 2);
    slider_row(col, "sigma yx", "Width of the background filter in the plane, in pixels", &N.sigma_yx, 0, 5, 0.05, 2);
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED)) {
        FilterJob *j = calloc(1, sizeof *j);
        j->in = l->data; j->sigma[0] = N.sigma_z; j->sigma[1] = j->sigma[2] = N.sigma_yx; j->cmap = l->cmap;
        snprintf(j->name, sizeof j->name, "%s", l->name);
        snprintf(j->channel, sizeof j->channel, "%s", l->name);
        app_job("Filtering the background\xe2\x80\xa6", filter_work, filter_done, j);
    }
    cut_left(&row, GAP);
    if (ui_button(cut_left(&row, S(190)), "Write sigma to the config", busy() ? UI_DISABLED : 0)) write_config("sigma", "spots", "sigma", triple(N.sigma_z, N.sigma_yx));
    cut_top(col, GAP);
    app_note(col, "Removes the background of the chosen channel (a Gaussian of this width is subtracted). The result is the layer \"<channel> background filtered\".", false);
}

/* ---- Detect ---- */
typedef struct { Arr in; EngineDetect out; Table spots; double threshold, scale[3], radius[3]; char channel[48]; int cmap; u32 *above; Peak *peak; int peaks; EngineLook *look; Viewer *nv; } DetectJob;
static void detect_work(void *ctx) {
    DetectJob *j = ctx;
    j->out = engine_detect(j->in, j->scale, j->radius, j->look);
    j->spots = engine_threshold(j->out.log, j->out.maxima, j->threshold);
    j->above = counts_above(j->out.log, j->out.maxima, &j->peak, &j->peaks);
    /* the LoG image and the local maxima are kept (hidden), so that Threshold need not compute them again */
    char *log_name = str_fmt("%s LoG filtered", j->channel), *max_name = str_fmt("%s local maxima", j->channel);
    j->nv = viewer_new();
    Layer *l = viewer_add_image(j->nv, log_name, j->out.log, viewer_colormaps[j->cmap]);
    l->proj = j->out.log_projection;
    snprintf(l->channel, sizeof l->channel, "%s", j->channel);
    l->visible = false;
    l = viewer_add_labels(j->nv, max_name, j->out.maxima, COLORS_RANDOM);
    snprintf(l->channel, sizeof l->channel, "%s", j->channel);
    l->visible = false;
    projections_of(j->nv);
    mem_free(log_name); mem_free(max_name);
}
static void detect_done(void *ctx, const char *error) {
    DetectJob *j = ctx;
    engine_look_release(j->look);
    if (error) { stage_end(); set_status(true, "%.800s", error); app_error("Spot detection", error); free(j); return; }
    Viewer *v = A.viewer;
    char *log_name = str_fmt("%s LoG filtered", j->channel), *max_name = str_fmt("%s local maxima", j->channel);
    char *name = str_fmt("%s spots detected thr=%g", j->channel, j->threshold);
    drop_layer(log_name); drop_layer(max_name);
    { char *glint = str_fmt("%s spots detected (Glint)", j->channel); drop_layer(glint); mem_free(glint); }
    for (int i = v->layers.n - 1; i >= 0; i--) {              /* spots of an earlier run of this channel */
        char *prefix = str_fmt("%s spots detected thr=", j->channel);
        if (str_starts(v->layers.v[i]->name, prefix)) viewer_remove(v, v->layers.v[i]);
        mem_free(prefix);
    }
    viewer_add_from(v, j->nv);
    spots_layer(name, j->channel, j->spots, SYM_DISC, 10);
    Meta *m = meta_of(j->channel);
    m->threshold = j->threshold;
    mem_free(m->above);
    mem_free(m->peak);
    m->peak = j->peak; m->peaks = j->peaks;
    stage_result(m->peak, m->peaks, j->threshold);
    m->above = j->above; m->log = j->out.log.p;
    memcpy(m->scale, j->scale, sizeof m->scale);
    memcpy(m->radius, j->radius, sizeof m->radius);
    N.threshold2 = j->threshold;
    list_layers(LAYER_IMAGE);                                  /* the filtered channel stays chosen, not the new LoG image */
    for (int i = 0; i < N.count; i++) if (N.layers[i]->data.p == j->in.p) N.image = i;
    set_status(false, "%d spot(s) detected in %s at threshold %g.", j->spots.n, j->channel, j->threshold);
    mem_free(log_name); mem_free(max_name); mem_free(name); mem_free(j->spots.v);
    free(j);
}
/* Glint: the network sees the raw stack of the channel and those of the other spot channels */
typedef struct { Arr in[8]; int n, target; EngineGlint out; double scale[3], radius[3]; char channel[48]; EngineLook *look; Peak *peak; } GlintJob;
static int by_score(const void *a, const void *b) { float x = ((const Peak *)a)->v, y = ((const Peak *)b)->v; return (x < y) - (x > y); }
static void glint_work(void *ctx) {
    GlintJob *j = ctx;
    j->out = engine_glint(j->in, j->n, j->target, NULL, j->look);
    j->peak = NEW(Peak, j->out.candidates + 1);
    for (int i = 0; i < j->out.candidates; i++) { const EngineCandidate *c = &j->out.all[i]; j->peak[i] = (Peak){ c->z, c->y, c->x, c->score }; }
    qsort(j->peak, (size_t)j->out.candidates, sizeof *j->peak, by_score);
    mem_free(j->out.all);
}
static void glint_done(void *ctx, const char *error) {
    GlintJob *j = ctx;
    engine_look_release(j->look);
    if (error) { stage_end(); set_status(true, "%.800s", error); app_error("Glint", error); free(j); return; }
    Viewer *v = A.viewer;
    char *name = str_fmt("%s spots detected (Glint)", j->channel), *prefix = str_fmt("%s spots detected thr=", j->channel);
    for (int i = v->layers.n - 1; i >= 0; i--) if (str_starts(v->layers.v[i]->name, prefix)) viewer_remove(v, v->layers.v[i]);   /* of the threshold */
    spots_layer(name, j->channel, j->out.spots, SYM_DISC, 10);
    Meta *m = meta_of(j->channel);
    m->threshold = j->out.cut;
    mem_free(m->glint);
    m->glint = j->peak; m->candidates = j->out.candidates; m->cut = j->out.cut;
    stage_result(m->glint, m->candidates, m->cut);
    memcpy(m->scale, j->scale, sizeof m->scale);
    memcpy(m->radius, j->radius, sizeof m->radius);
    if (j->out.no_valley) set_status(true, "Glint found no clear gap between spots and background in %s, so it kept almost nothing (%d spots). Look at this channel by eye.", j->channel, j->out.spots.n);
    else set_status(false, "Glint found %d spot(s) in %s, cut %.3f set by the %d candidates of this image (%s).", j->out.spots.n, j->channel, j->out.cut,
                    j->out.candidates, j->out.on_card ? "graphics card" : "processor");
    mem_free(name); mem_free(prefix); mem_free(j->out.spots.v);
    free(j);
}
/* the raw stacks of the spot channels (Read image puts them in the group "raw"; DAPI is not a spot channel) */
static bool glint_inputs(GlintJob *j, const char *channel) {
    Viewer *v = A.viewer;
    j->n = 0; j->target = -1;
    for (int i = v->layers.n - 1; i >= 0; i--) {
        Layer *l = v->layers.v[i];
        if (l->kind != LAYER_IMAGE || l->data.d < 2 || !str_eq(l->group, "raw") || str_eq(l->name, "DAPI")) continue;
        if (j->n == COUNT(j->in)) return false;
        if (str_eq(l->name, channel)) j->target = j->n;
        j->in[j->n++] = l->data;
    }
    return j->target >= 0;
}
static void detect_glint(Rect *col, Layer *l) {
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED)) {
        GlintJob *j = calloc(1, sizeof *j);
        snprintf(j->channel, sizeof j->channel, "%s", channel_of(l));
        j->scale[0] = N.scale_z; j->scale[1] = j->scale[2] = N.scale_yx;
        j->radius[0] = N.radius_z; j->radius[1] = j->radius[2] = N.radius_yx;
        if (str_eq(j->channel, "DAPI")) { set_status(true, "DAPI is not a spot channel: choose a FISH channel."); free(j); }
        else if (!glint_inputs(j, j->channel)) { set_status(true, "Glint needs the raw z-stacks of the spot channels: read the image again (Read image tab) and do not remove its channels."); free(j); }
        else {
            j->look = stage_start(true, j->channel, channel_color(j->channel), j->in[0].h, j->in[0].w);
            app_job("Glint is looking for spots\xe2\x80\xa6", glint_work, glint_done, j);
        }
    }
    cut_top(col, GAP);
    Meta *m = l ? meta_of(channel_of(l)) : NULL;
    if (m && m->glint) {                                        /* how it came to its cut */
        double count[20] = {0}, way = m->cut;
        for (int i = 0; i < m->candidates; i++) count[MIN((int)((double)m->glint[i].v * 20), 19)]++;
        stage_level(channel_of(l), &way);
        stage_histogram(cut_top(col, S(64)), "scores", count, 20, 0, 1, way, channel_color(channel_of(l)), "candidates with a score of");
        cut_top(col, S(4));
        char t[200];
        snprintf(t, sizeof t, "%d of %d candidates kept: Glint put its cut (the white line) at %.3f, in the valley between background and spots.",
                 stage_count(m->glint, m->candidates, m->cut), m->candidates, m->cut);
        if (m->cut == 0.8) snprintf(t, sizeof t, "No valley between background and spots: the cut stays at 0.8 and keeps almost nothing.");
        app_note(col, t, false);
        cut_top(col, GAP);
    }
    row = cut_top(col, ROW);
    if (ui_button(row, "Use Glint in the pipeline (write to the config)", !busy() ? 0 : UI_DISABLED)) write_config("detector", "spots", "detector", json_str("network"));
    cut_top(col, GAP);
    app_note(col, "Glint is slower than LoG detection (a full image can take a minute here, longer without a graphics card), and its spot counts might "
             "be off in certain cases. LoG detection is the standard.", true);
    app_note(col, "Glint works on the raw channel, whichever layer of it is chosen, and looks at the other spot channels too. It sets its own cut, so "
             "threshold and spot radius are not used; it was trained on voxels of 200 x 65 x 65 nm. Here the cut comes from all candidates of the "
             "image; the pipeline uses those inside the cells, so its counts can differ a little. Gives the layer \"<channel> spots detected (Glint)\".", false);
}
static void write_threshold(const char *channel, double threshold) {
    char *block = str_fmt("channels/%s", channel);
    write_config("threshold", block, "threshold", json_int((double)(i64)threshold));
    mem_free(block);
}
static void detect_tab(Rect *col) {
    static const char *const DETECTORS[] = { "LoG detection (standard)", "Glint (neural network)" };
    Rect choice = app_field(col, "detector");
    ui_combo(choice, "detector", DETECTORS, 2, &N.detector, 0);
    Layer *l = layer_row(col, "img layer", LAYER_IMAGE, &N.image);
    if (N.detector == 1) { detect_glint(col, l); return; }
    slider_row(col, "threshold", "Spots are the local maxima of the LoG-filtered image above this value", &N.threshold, 0, 200, 1, 0);
    double scale[2] = { N.scale_z, N.scale_yx }, radius[2] = { N.radius_z, N.radius_yx };
    if (l) live_count(col, channel_of(l), N.threshold, 200, scale, radius);
    slider_row(col, "scale z", "Size of a voxel along z in nm", &N.scale_z, 0, 2000, 5, 1);
    slider_row(col, "scale yx", "Size of a pixel in nm", &N.scale_yx, 0, 2000, 5, 1);
    slider_row(col, "spot radius z", "Expected radius of a spot along z in nm", &N.radius_z, 0, 2000, 10, 1);
    slider_row(col, "spot radius yx", "Expected radius of a spot in the plane in nm", &N.radius_yx, 0, 2000, 10, 1);
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED)) {
        if (N.scale_z <= 0 || N.scale_yx <= 0 || N.radius_z <= 0 || N.radius_yx <= 0) set_status(true, "scale and spot radius must be above 0.");
        else {
            DetectJob *j = calloc(1, sizeof *j);
            j->in = l->data; j->threshold = N.threshold; j->cmap = l->cmap;
            j->scale[0] = N.scale_z; j->scale[1] = j->scale[2] = N.scale_yx;
            j->radius[0] = N.radius_z; j->radius[1] = j->radius[2] = N.radius_yx;
            snprintf(j->channel, sizeof j->channel, "%s", channel_of(l));
            j->look = stage_start(false, j->channel, channel_color(j->channel), j->in.h, j->in.w);
            app_job("Detecting spots\xe2\x80\xa6", detect_work, detect_done, j);
        }
    }
    cut_top(col, GAP);
    row = cut_top(col, ROW);
    if (ui_button(row, "Write scale, spot radius and threshold to the config", l && !busy() ? 0 : UI_DISABLED)) {
        write_config("scale", "spots", "scale", triple(N.scale_z, N.scale_yx));
        if (!N.bad) write_config("spot_radius", "spots", "spot_radius", triple(N.radius_z, N.radius_yx));
        if (!N.bad) write_threshold(channel_of(l), N.threshold);
        if (!N.bad) set_status(false, "scale, spot_radius and the threshold of %s written to %s.", channel_of(l), path_name(A.cfg_file));
    }
    cut_top(col, GAP);
    app_note(col, "Run on a background-filtered channel. Gives the layers \"<channel> LoG filtered\" and \"<channel> local maxima\" (hidden) and the spots; "
             "in the colour of the channel, duller outside the cells (when cell masks are open).", false);
}

/* ---- Threshold ---- */
typedef struct { Arr log, maxima; Table spots; double threshold; char channel[48]; } ThresholdJob;
static void threshold_work(void *ctx) { ThresholdJob *j = ctx; j->spots = engine_threshold(j->log, j->maxima, j->threshold); }
static void threshold_done(void *ctx, const char *error) {
    ThresholdJob *j = ctx;
    if (error) { set_status(true, "%.800s", error); app_error("Threshold", error); free(j); return; }
    Viewer *v = A.viewer;
    for (int i = v->layers.n - 1; i >= 0; i--) {
        char *prefix = str_fmt("%s spots thresholded thr=", j->channel);
        if (str_starts(v->layers.v[i]->name, prefix)) viewer_remove(v, v->layers.v[i]);
        mem_free(prefix);
    }
    char *name = str_fmt("%s spots thresholded thr=%g", j->channel, j->threshold);
    spots_layer(name, j->channel, j->spots, SYM_DISC, 10);
    meta_of(j->channel)->threshold = j->threshold;
    set_status(false, "%d spot(s) in %s at threshold %g.", j->spots.n, j->channel, j->threshold);
    mem_free(name); mem_free(j->spots.v);
    free(j);
}
static void threshold_tab(Rect *col) {
    Layer *l = layer_row(col, "spots layer", LAYER_POINTS, &N.points);
    slider_row(col, "threshold", "Keep the local maxima of the LoG-filtered image above this value", &N.threshold2, 0, 2000, 1, 0);
    if (l) live_count(col, channel_of(l), N.threshold2, 2000, NULL, NULL);
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED)) {
        const char *channel = channel_of(l);
        char *log_name = str_fmt("%s LoG filtered", channel), *max_name = str_fmt("%s local maxima", channel);
        Layer *lg = viewer_find(A.viewer, log_name), *mx = viewer_find(A.viewer, max_name);
        if (!lg || !mx) set_status(true, "Run Detect for %s first: its \"LoG filtered\" and \"local maxima\" layers are needed.", channel);
        else {
            ThresholdJob *j = calloc(1, sizeof *j);
            j->log = lg->data; j->maxima = mx->data; j->threshold = N.threshold2;
            snprintf(j->channel, sizeof j->channel, "%s", channel);
            app_job("Thresholding\xe2\x80\xa6", threshold_work, threshold_done, j);
        }
        mem_free(log_name); mem_free(max_name);
    }
    cut_left(&row, GAP);
    if (ui_button(cut_left(&row, S(210)), "Write threshold to the config", l && !busy() ? 0 : UI_DISABLED)) write_threshold(channel_of(l), N.threshold2);
    cut_top(col, GAP);
    app_note(col, "Tries another threshold on the spots of Detect without computing the filter again. The result is the layer \"<channel> spots thresholded thr=...\".", false);
}

/* ---- Decompose ---- */
typedef struct { Arr in; Table spots; EngineDecompose out; double scale[3], radius[3], alpha, beta, gamma, threshold; char channel[48]; } DecomposeJob;
static void decompose_work(void *ctx) { DecomposeJob *j = ctx; j->out = engine_decompose(j->in, j->spots, j->scale, j->radius, j->alpha, j->beta, j->gamma); }
static void decompose_done(void *ctx, const char *error) {
    DecomposeJob *j = ctx;
    mem_free(j->spots.v);
    if (error) { set_status(true, "%.800s", error); app_error("Decomposition", error); free(j); return; }
    char *regions = str_fmt("%s dense regions thr=%g", j->channel, j->threshold), *name = str_fmt("%s spots decomposed thr=%g", j->channel, j->threshold);
    Layer *r = spots_layer(regions, j->channel, j->out.regions, SYM_RING, 16);
    for (int i = 0; i < r->points.n; i++) r->points.v[i].color = 0xff00ffff;
    r->z_range = 0;                                            /* on their own plane, as rings around the spots */
    spots_layer(name, j->channel, j->out.spots, SYM_DOT, 10);
    set_status(false, "%d dense region(s), %d spot(s) after decomposition in %s.", j->out.regions.n, j->out.spots.n, j->channel);
    mem_free(regions); mem_free(name); mem_free(j->out.spots.v); mem_free(j->out.regions.v);
    free(j);
}
static void decompose_tab(Rect *col) {
    Layer *l = layer_row(col, "point layer", LAYER_POINTS, &N.points);
    slider_row(col, "alpha", "Intensity of one molecule as a fraction of the reference spot; lower = more molecules per dense region", &N.alpha, 0, 1, 0.05, 2);
    slider_row(col, "beta", "A dense region must be at least beta x the reference spot; lower = more regions", &N.beta, 0, 100, 0.5, 2);
    slider_row(col, "gamma", "Width of the denoising filter before the regions are found (x spot radius)", &N.gamma, 0, 10, 0.5, 2);
    Rect row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED)) {
        const char *channel = channel_of(l);
        Layer *raw = viewer_find(A.viewer, channel);
        Meta *m = meta_of(channel);
        if (!raw || raw->kind != LAYER_IMAGE) set_status(true, "The raw channel layer \"%s\" is needed for the decomposition.", channel);
        else if (m->scale[0] <= 0) set_status(true, "Run Detect for %s first (the decomposition uses its scale and spot radius).", channel);
        else {
            DecomposeJob *j = calloc(1, sizeof *j);
            j->in = raw->data; j->alpha = N.alpha; j->beta = N.beta; j->gamma = N.gamma; j->threshold = m->threshold;
            memcpy(j->scale, m->scale, sizeof j->scale);
            memcpy(j->radius, m->radius, sizeof j->radius);
            snprintf(j->channel, sizeof j->channel, "%s", channel);
            j->spots.n = l->points.n; j->spots.cols = 3;
            j->spots.v = NEW(i64, (size_t)l->points.n * 3 + 1);
            for (int i = 0; i < l->points.n; i++) { j->spots.v[3 * i] = (i64)l->points.v[i].z; j->spots.v[3 * i + 1] = (i64)l->points.v[i].y; j->spots.v[3 * i + 2] = (i64)l->points.v[i].x; }
            app_job("Decomposing dense regions\xe2\x80\xa6", decompose_work, decompose_done, j);
        }
    }
    cut_left(&row, GAP);
    if (ui_button(row, "Write alpha, beta, gamma to the config", busy() ? UI_DISABLED : 0)) {
        Json *d = json_dict();
        double v[3] = { N.alpha, N.beta, N.gamma };
        static const char *const keys[] = { "alpha", "beta", "gamma" };
        for (int i = 0; i < 3; i++) json_set(d, keys[i], v[i] == (double)(i64)v[i] ? json_int(v[i]) : json_float(v[i]));
        write_config("decomposition", "spots", "decomposition", d);
    }
    cut_top(col, GAP);
    app_note(col, "Splits bright, dense regions into single molecules (Big-FISH decompose_dense). The same settings are used for every channel. "
             "Gives \"<channel> dense regions\" (rings) and \"<channel> spots decomposed\" (crosses).", false);
}

void tuning_panel(Rect r) {
    if (A.viewer->w > 0 && !A.viewer->projections) { A.viewer->voxel_z = N.scale_z; A.viewer->voxel_xy = N.scale_yx; }      /* for the 3D view */
    start_once();
    static const char *const tabs[] = { "Read image", "Filter", "Detect", "Threshold", "Decompose" };
    ui_tabs(cut_top(&r, S(28)), tabs, 5, &A.sub[1]);
    cut_top(&r, S(8));
    Rect whole = r;
    r = app_page_begin("tuning page", A.sub[1], r);
    Rect col = ui_scroll_begin("tuning tab", r);
    switch (A.sub[1]) {
    case 0: read_tab(&col); break;
    case 1: filter_tab(&col); break;
    case 2: detect_tab(&col); break;
    case 3: threshold_tab(&col); break;
    default: decompose_tab(&col);
    }
    ui_separator(&col);
    app_note(&col, N.status, N.bad);
    ui_scroll_end(col);
    app_page_end(whole);
}
