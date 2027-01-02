/* app_tuning.c - the "Spot tuning" panel: Read image | Filter | Detect | Threshold | Decompose (the magicgui widgets of
   the plugin's _widget.py). Every stage runs in the background through engine.h and shows its result as layers; the
   values that worked can be written to the config file. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "stage.h"
#include "land.h"
#include "check.h"
#include "imgproc.h"

typedef struct {
    char channel[48];
    double threshold, scale[3], radius[3];      /* what the spots of a channel were detected with */
    const void *log;                            /* the LoG image that `above` was made from */
    u32 *above;                                 /* above[t]: how many spots there are above threshold t (COUNT_FROM..65535) */
    Peak *peak; int peaks;                      /* those spots, the brightest first */
    Peak *glint; int candidates; double cut, pace;    /* idem of Glint: all candidates with their score, the cut it set, and its seconds per megapixel */
    const void *filtered; Area done;            /* this filtered stack is only filled in there (see "an area") */
} Meta;
static struct {
    char vsi[2048], dic[2048], status[900];
    bool bad, started;
    int to_filter, image, points;                          /* the chosen layers (index in the lists below) */
    int detector;                               /* Detect: 0 = threshold, 1 = Glint */
    double sigma_z, sigma_yx, threshold, scale_z, scale_yx, radius_z, radius_yx, threshold2, alpha, beta, gamma;
    Meta meta[24];
    int metas;
    const char *names[64];
    Layer *layers[64];
    int count;
    bool again, again_drawn; int again_tab; long again_as;     /* Run was pressed and waits for a z-stack */
    long as;                                    /* the image in the viewer that all this is about: Viewer.emptied */
    char of[48];                                /* the channel that the threshold belongs to */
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
u32 *tuning_counts_above(Arr log, Arr maxima, Peak **peak, int *peaks) {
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

/* ---- an area drawn over the image: only that part is computed. The stacks keep the size of the image, with nothing
   outside the area, so that every position and layer stays as it is. A filter also needs what lies just around the area:
   with this margin the spots in it are the same as those of the whole image ---- */
enum { MARGIN = 48 };
static Area whole_of(Arr a) { return (Area){ 0, 0, a.h, a.w }; }
static Area wider(Area a, int by, Arr in) { return (Area){ MAX(a.y0 - by, 0), MAX(a.x0 - by, 0), MIN(a.y1 + by, in.h), MIN(a.x1 + by, in.w) }; }
static bool inside(Area a, Area b) { return a.y0 >= b.y0 && a.x0 >= b.x0 && a.y1 <= b.y1 && a.x1 <= b.x1; }
static Area area_now(Arr in) { Area a = whole_of(in); return A.viewer->area_on && inside(A.viewer->area, a) ? A.viewer->area : a; }
static void copy_part(Arr from, Arr to, Area part, int from_y, int from_x, int to_y, int to_x) {      /* part: in pixels of the image; the corners: where the pictures lie in it */
    size_t s = (size_t)type_size(from.type), n = (size_t)(part.x1 - part.x0) * s;
    for (int z = 0; z < from.d; z++) for (int y = part.y0; y < part.y1; y++)
        memcpy((char *)to.p + (((size_t)z * (size_t)to.h + (size_t)(y - to_y)) * (size_t)to.w + (size_t)(part.x0 - to_x)) * s,
               (const char *)from.p + (((size_t)z * (size_t)from.h + (size_t)(y - from_y)) * (size_t)from.w + (size_t)(part.x0 - from_x)) * s, n);
}
static bool all_of(Arr in, Area a) { return !a.y0 && !a.x0 && a.y1 == in.h && a.x1 == in.w; }
static Arr cut_out(Arr in, Area a) {                        /* the whole image: the stack itself */
    if (all_of(in, a)) return in;
    Arr out = arr_new(in.type, in.d, a.y1 - a.y0, a.x1 - a.x0);
    copy_part(in, out, a, 0, 0, a.y0, a.x0);
    return out;
}
static Arr put_back(Arr part, Area lies, Area keep, int h, int w) {      /* `part` lies there in the image; only `keep` of it counts */
    if (part.h == h && part.w == w && keep.y1 - keep.y0 == h && keep.x1 - keep.x0 == w) return part;
    Arr out = arr_new(part.type, part.d, h, w);
    copy_part(part, out, keep, lies.y0, lies.x0, 0, 0);
    arr_free(&part);
    return out;
}
static bool in_area(Area a, double y, double x) { return y >= a.y0 && y < a.y1 && x >= a.x0 && x < a.x1; }
static void area_row(Rect *col, Arr in) {
    Viewer *v = A.viewer;
    static bool was;
    if (was && !v->area_on && !v->area_drag) set_status(false, "The whole image again: press Run.");
    was = v->area_on;
    Rect r = app_field(col, "area"), all = r;
    char t[60] = "whole image";
    if (v->area_on && in.p) snprintf(t, sizeof t, "%d x %d pixels", v->area.x1 - v->area.x0, v->area.y1 - v->area.y0);
    Rect b = cut_right(&r, S(138));
    draw_text_in(r, t, FONT_NORMAL, T.text, ALIGN_LEFT);
    if (v->area_on && !v->area_wanted) { if (ui_button(b, "Whole image", 0)) v->area_on = false; }
    else if (ui_button(b, v->area_wanted ? "Drag over the image" : "Select an area", !in.p ? UI_DISABLED : v->area_wanted ? UI_ON : 0)) v->area_wanted = !v->area_wanted;
    ui_tooltip(all, "Drag over the image: only that part is computed, which is much faster.\nShift + drag does it at once. The pipeline always takes the whole image.");
}
/* for --test-glint: the button is pressed by the program. 1: Run, 2: Try it on other images */
static int press;
static bool press_now(int which) { if (press != which) return false; press = 0; return true; }
/* the same settings on other images: check.c */
static void try_on_others(Rect *col, const char *channel, bool glint, double threshold) {
    if (check_shows(channel, glint) || !N.vsi[0]) return;
    const Meta *m = meta_of(channel);
    Rect other = cut_top(col, ROW);
    if (!glint) { cut_left(&other, S(128)); other = cut_left(&other, S(210)); }
    if (ui_button(other, "Try it on other images", A.jobs || pipeline_running() ? UI_DISABLED : 0) || (glint && press_now(2))) {
        CheckSettings s = { .threshold = threshold, .color = channel_color(channel), .sigma = { N.sigma_z, N.sigma_yx, N.sigma_yx }, .glint = glint };
        /* Glint is slow, so it looks at a part. Its cut, and so the number of spots, depends on what is in that part: the size is therefore
           always the same, on every computer, and never follows the speed or the exact size of the area. Less than 512 holds too few spots */
        const Viewer *v = A.viewer;
        if (glint && v->area_on) s.part = MAX(v->area.y1 - v->area.y0, v->area.x1 - v->area.x0) <= 512 ? 512 : 1024;
        else if (glint) s.part = 1024;
        snprintf(s.cfg, sizeof s.cfg, "%s", A.cfg_file);
        snprintf(s.image, sizeof s.image, "%s", N.vsi);
        snprintf(s.channel, sizeof s.channel, "%s", channel);
        char *filtered = str_fmt("%s background filtered", channel);
        Layer *f = viewer_find(A.viewer, filtered);
        if (f && f->kind == LAYER_IMAGE) s.bright = f->auto_hi;
        mem_free(filtered);
        memcpy(s.scale, m->scale, sizeof s.scale);
        memcpy(s.radius, m->radius, sizeof s.radius);
        check_start(&s);
    }
    ui_tooltip(other, glint ? "Shows Glint's spots in three other images of the same folder. It sets its cut for each of them." : "Shows three other images of the same folder below this one. Their spots follow the slider.");
    cut_top(col, GAP);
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
    Rect why = cut_top(col, S(20));                            /* what the dots in the image are; the row stays, so that nothing below it jumps */
    cut_left(&why, S(128));
    if (threshold >= COUNT_FROM && threshold != m->threshold) {
        int is = (int)m->above[(int)CLAMP(threshold, 0, 65535)], was = (int)m->above[(int)CLAMP(m->threshold, 0, 65535)];
        for (int k = 0; k < (is == was ? 1 : 2); k++) {
            char w2[64];
            if (!k) snprintf(w2, sizeof w2, "%d kept", MIN(is, was)); else snprintf(w2, sizeof w2, "%d %s", abs(is - was), is < was ? "dropped" : "added");
            draw_disc(why.x + S(5), why.y + why.h / 2.0, 4 * ui_scale, !k ? stage_kept_color(channel_color(channel)) : is < was ? STAGE_DROPPED : STAGE_ADDED);
            cut_left(&why, S(14));
            draw_text_in(cut_left(&why, text_width(w2, FONT_SMALL) + S(14)), w2, FONT_SMALL, T.text, ALIGN_LEFT);
        }
    }
    cut_top(col, S(4));
    check_threshold(channel, threshold);
    try_on_others(col, channel, false, threshold);
}
static void list_layers(LayerKind kind, bool unfiltered) {
    Viewer *v = A.viewer;
    N.count = 0;
    for (int i = v->layers.n - 1; i >= 0 && N.count < COUNT(N.names); i--) {
        Layer *l = v->layers.v[i];
        if (l->kind != kind) continue;
        /* spots to start from: not the signs on the cells, and not what a decomposition made of them */
        if (kind == LAYER_POINTS && (l->symbol == SYM_SQUARE || l->symbol == SYM_TEXT || strstr(l->name, "decomposed") || strstr(l->name, "dense regions"))) continue;
        if (kind == LAYER_IMAGE && l->data.d < 2 && !(viewer_stack_to_come(v, l) && (*l->channel || str_eq(l->name, "DAPI")))) continue;
        if (unfiltered && (str_eq(l->group, "filtered") || str_ends(l->name, " LoG filtered"))) continue;
        N.layers[N.count] = l; N.names[N.count++] = l->name;
    }
}
static Layer *layer_row(Rect *col, const char *label, LayerKind kind, bool unfiltered, int *choice) {
    list_layers(kind, unfiltered);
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

/* An image that the pipeline opened is there as projections; its z-stacks are read when Run needs them, and then Run goes on by itself */
static bool have_stack(Layer *l) {
    if (l->data.d > 1 || !A.viewer->projections) return true;
    if (l->flat) l->needed = -1;
    N.again = l->needed >= 0; N.again_tab = A.sub[1]; N.again_as = A.viewer->emptied;
    if (N.again) { l->needed = 1; set_status(false, "Reading the z-stack of %s\xe2\x80\xa6", l->name); ui_refresh(); }
    else { l->needed = 0; set_status(true, "The z-stack of %s could not be read.", l->name); }
    return false;
}
static bool run_now(bool pressed) {
    if (busy() || !(pressed || N.again)) return false;
    if (pressed) N.again_drawn = false;
    N.again = false;
    return true;
}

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
    char *counted = str_fmt("%s decomposed spots", channel);   /* of the pipeline: they belong to its own threshold */
    Layer *old = viewer_find(v, counted);
    if (old) old->visible = false;
    mem_free(counted);
    list_layers(LAYER_POINTS, false);                          /* the next tab goes on with these spots */
    for (int i = 0; i < N.count; i++) if (N.layers[i] == l) N.points = i;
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
static void forget(void) {                                  /* another image is open */
    for (int i = 0; i < N.metas; i++) { mem_free(N.meta[i].above); mem_free(N.meta[i].peak); mem_free(N.meta[i].glint); }
    N.metas = 0;
    N.as = A.viewer->emptied;
    N.to_filter = N.image = N.points = 0;
    N.again = false; N.of[0] = 0;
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
    land_end();
    forget();
    set_status(false, "%d channel(s) read from %s. Only the first channel is shown: tick the others in the layer list.", j->channels, path_name(j->vsi));
    plat_title("spot tuning - buddy");
    free(j);
}
static void values_of_config(void) {
    /* the settings of the config are the starting values of the other tabs */
    double v[3];
    ConfigForm *f = &A.form;
    if (f->loaded) {
        if (sscanf(f->sigma, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.sigma_z = v[0]; N.sigma_yx = v[1]; }
        if (sscanf(f->scale, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.scale_z = v[0]; N.scale_yx = v[1]; }
        if (sscanf(f->spot_radius, "%lf , %lf , %lf", &v[0], &v[1], &v[2]) == 3) { N.radius_z = v[0]; N.radius_yx = v[1]; }
        N.alpha = f->alpha; N.beta = f->beta; N.gamma = f->gamma;
    }
}
/* The pipeline (or Correct images) opened an image: go on with the values it was computed with. Its own file is the one that
   "Try it on other images" looks beside. */
static void of_pipeline(void) {
    stage_end();
    land_end();
    forget();
    values_of_config();
    N.vsi[0] = N.dic[0] = 0;
    char *path = path_join(review_open_folder_name(), "img.json");
    Guard g;
    if (TRY(&g)) {
        Json *img = json_load(path);
        const Json *s = json_get(json_get(json_get(img, "results"), "settings"), "spots");
        const Json *sigma = json_get(s, "sigma"), *scale = json_get(s, "scale"), *radius = json_get(s, "spot_radius");
        if (sigma && sigma->type == J_LIST && sigma->n == 3) { N.sigma_z = json_num(sigma->v[0], N.sigma_z); N.sigma_yx = json_num(sigma->v[1], N.sigma_yx); }
        if (scale && scale->type == J_LIST && scale->n == 3) { N.scale_z = json_num(scale->v[0], N.scale_z); N.scale_yx = json_num(scale->v[1], N.scale_yx); }
        if (radius && radius->type == J_LIST && radius->n == 3) { N.radius_z = json_num(radius->v[0], N.radius_z); N.radius_yx = json_num(radius->v[1], N.radius_yx); }
        const char *file = json_text(json_get(img, "vsi_file"), ""), *dic = json_text(json_get(img, "cell_file"), "");
        char *a = path_join(A.inputdir, file), *b = path_join(A.inputdir, dic);
        if (*file && file_exists(a)) { snprintf(N.vsi, sizeof N.vsi, "%s", a); if (*dic && file_exists(b)) snprintf(N.dic, sizeof N.dic, "%s", b); }
        guard_ok(&g);
    }
    set_status(false, "%s is open from the pipeline. What you try here does not change its results.", review_open_name());
}
static void read_start(void *ctx) {
    (void)ctx;
    ReadJob *j = calloc(1, sizeof *j);
    snprintf(j->cfg, sizeof j->cfg, "%s", A.cfg_file);
    snprintf(j->vsi, sizeof j->vsi, "%s", N.vsi);
    snprintf(j->dic, sizeof j->dic, "%s", N.dic);
    values_of_config();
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
    start_once();                             /* else the first look at the panel would put its own values over those of the config */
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
typedef struct { Arr in; Area area, done; const void *out; Viewer *nv; double sigma[3]; char name[200], channel[48]; int cmap; } FilterJob;
static void filter_work(void *ctx) {
    FilterJob *j = ctx;
    j->done = wider(j->area, MARGIN, j->in);
    Area lies = wider(j->done, (int)ceil(4 * j->sigma[1]) + 2, j->in);
    Arr part = cut_out(j->in, lies), out = engine_filter(part, j->sigma);
    if (part.p != j->in.p) arr_free(&part);
    Arr top = max_project_all_cores(out);
    double limits[2], full[2];
    bool contrast = app_auto_contrast(out, "filtered", NULL, limits, full);
    out = put_back(out, lies, j->done, j->in.h, j->in.w);
    j->out = out.p;
    char *name = str_fmt("%s background filtered", j->name);
    j->nv = viewer_new();
    Layer *l = viewer_add_image(j->nv, name, out, viewer_colormaps[j->cmap]);
    snprintf(l->channel, sizeof l->channel, "%s", j->channel);
    snprintf(l->group, sizeof l->group, "filtered");
    l->proj = put_back(top, lies, j->done, j->in.h, j->in.w);
    if (contrast) {
        l->range_lo = full[0]; l->range_hi = full[1];
        l->lo = l->auto_lo = limits[0]; l->hi = l->auto_hi = limits[1];
    }
    mem_free(name);
}
static void filter_show(const FilterJob *j);
static void filter_done(void *ctx, const char *error) {
    FilterJob *j = ctx;
    if (error) { set_status(true, "%.800s", error); app_error("Background filter", error); free(j); return; }
    filter_show(j);
    set_status(false, "%s background filtered made (sigma %g, %g, %g).", j->name, j->sigma[0], j->sigma[1], j->sigma[2]);
    free(j);
}
static void filter_show(const FilterJob *j) {
    char *name = str_fmt("%s background filtered", j->name);
    drop_layer(name);
    viewer_add_from(A.viewer, j->nv);
    viewer_select(A.viewer, viewer_find(A.viewer, name));
    Layer *raw = viewer_find(A.viewer, j->name);               /* it would lie over the result; its box in the list brings it back */
    if (raw && str_eq(raw->group, "raw")) raw->visible = false;
    viewer_wipe();
    list_layers(LAYER_IMAGE, false);                           /* Detect goes on with the result, Filter keeps the channel it has */
    for (int i = 0; i < N.count; i++) if (str_eq(N.layers[i]->name, name)) N.image = i;
    list_layers(LAYER_IMAGE, true);
    for (int i = 0; i < N.count; i++) if (str_eq(N.layers[i]->name, j->name)) N.to_filter = i;
    Meta *m = meta_of(j->channel);
    m->filtered = j->out; m->done = j->done;
    mem_free(name);
}
static void filter_fill(FilterJob *j, const Layer *l) {
    j->in = l->data; j->area = area_now(l->data);
    j->sigma[0] = N.sigma_z; j->sigma[1] = j->sigma[2] = N.sigma_yx; j->cmap = l->cmap;
    snprintf(j->name, sizeof j->name, "%s", l->name);
    snprintf(j->channel, sizeof j->channel, "%s", l->name);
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
static bool go_for_area(const Layer *l) {                    /* an area was drawn: at work at once */
    if (!A.viewer->area_new || !l || busy()) return false;
    A.viewer->area_new = false;
    return true;
}
static void filter_tab(Rect *col) {
    Layer *l = layer_row(col, "img layer", LAYER_IMAGE, true, &N.to_filter);
    slider_row(col, "sigma z", "Width of the background filter along z, in planes", &N.sigma_z, 0, 5, 0.05, 2);
    slider_row(col, "sigma yx", "Width of the background filter in the plane, in pixels", &N.sigma_yx, 0, 5, 0.05, 2);
    area_row(col, l ? l->data : (Arr){0});
    Rect row = cut_top(col, ROW);
    bool run = ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED) || go_for_area(l);
    if (l && run_now(run) && have_stack(l)) {
        FilterJob *j = calloc(1, sizeof *j);
        filter_fill(j, l);
        app_job("Filtering the background\xe2\x80\xa6", filter_work, filter_done, j);
    }
    cut_left(&row, GAP);
    if (ui_button(cut_left(&row, S(190)), "Write sigma to the config", busy() ? UI_DISABLED : 0)) write_config("sigma", "spots", "sigma", triple(N.sigma_z, N.sigma_yx));
    cut_top(col, GAP);
    app_note(col, "Removes the background of the chosen channel (a Gaussian of this width is subtracted). The result is the layer \"<channel> background filtered\".", false);
}

/* ---- Detect ---- */
typedef struct { Arr in; Area area; FilterJob filter; EngineDetect out; Table spots; double threshold, scale[3], radius[3]; char channel[48]; int cmap; u32 *above; Peak *peak; int peaks; EngineLook *look; Viewer *nv; } DetectJob;
static void detect_work(void *ctx) {
    DetectJob *j = ctx;
    if (j->filter.in.p) { filter_work(&j->filter); j->in = j->filter.nv->layers.v[0]->data; }      /* this area has not been filtered yet */
    Area lies = wider(j->area, MARGIN, j->in);
    int h = j->in.h, w = j->in.w;
    Arr part = cut_out(j->in, lies);
    j->out = engine_detect(part, j->scale, j->radius, j->look);
    if (part.p != j->in.p) {
        arr_free(&part);
        for (int z = 0; z < j->out.maxima.d; z++) for (int y = lies.y0; y < lies.y1; y++) for (int x = lies.x0; x < lies.x1; x++)      /* spots of the margin do not count */
            if (!in_area(j->area, y, x)) ((u8 *)j->out.maxima.p)[((size_t)z * (size_t)part.h + (size_t)(y - lies.y0)) * (size_t)part.w + (size_t)(x - lies.x0)] = 0;
    }
    j->spots = engine_threshold(j->out.log, j->out.maxima, j->threshold);
    j->above = tuning_counts_above(j->out.log, j->out.maxima, &j->peak, &j->peaks);
    for (int i = 0; i < j->spots.n; i++) { i64 *row = j->spots.v + (size_t)i * (size_t)j->spots.cols; row[1] += lies.y0; row[2] += lies.x0; }
    for (int i = 0; i < j->peaks; i++) { j->peak[i].y += (float)lies.y0; j->peak[i].x += (float)lies.x0; }
    if (j->out.log_projection.p) j->out.log_projection = put_back(j->out.log_projection, lies, j->area, h, w);
    j->out.log = put_back(j->out.log, lies, j->area, h, w);
    Arr maxima_top = max_project_all_cores(j->out.maxima);
    maxima_top = put_back(maxima_top, lies, j->area, h, w);
    j->out.maxima = put_back(j->out.maxima, lies, j->area, h, w);
    /* the LoG image and the local maxima are kept (hidden), so that Threshold need not compute them again */
    char *log_name = str_fmt("%s LoG filtered", j->channel), *max_name = str_fmt("%s local maxima", j->channel);
    j->nv = viewer_new();
    Layer *l = viewer_add_image(j->nv, log_name, j->out.log, viewer_colormaps[j->cmap]);
    l->proj = j->out.log_projection;
    snprintf(l->channel, sizeof l->channel, "%s", j->channel);
    l->visible = false;
    l = viewer_add_labels(j->nv, max_name, j->out.maxima, COLORS_RANDOM);
    l->proj = maxima_top;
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
    if (j->filter.in.p) filter_show(&j->filter);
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
    list_layers(LAYER_IMAGE, false);                           /* the filtered channel stays chosen, not the new LoG image */
    for (int i = 0; i < N.count; i++) if (N.layers[i]->data.p == j->in.p) N.image = i;
    set_status(false, "%d spot(s) detected in %s at threshold %g.", j->spots.n, j->channel, j->threshold);
    mem_free(log_name); mem_free(max_name); mem_free(name); mem_free(j->spots.v);
    free(j);
}
/* Glint: the network sees the raw stack of the channel and those of the other spot channels */
typedef struct { Arr in[8]; Area area; int n, target; EngineGlint out; double scale[3], radius[3]; char channel[48]; EngineLook *look; Peak *peak; double seconds; } GlintJob;
static int by_score(const void *a, const void *b) { float x = ((const Peak *)a)->v, y = ((const Peak *)b)->v; return (x < y) - (x > y); }
static void glint_work(void *ctx) {
    GlintJob *j = ctx;
    double from = now();
    Area lies = wider(j->area, MARGIN, j->in[0]);
    Arr part[8];
    for (int i = 0; i < j->n; i++) part[i] = cut_out(j->in[i], lies);
    j->out = engine_glint(part, j->n, j->target, NULL, j->look);
    j->seconds = now() - from;
    for (int i = 0; i < j->n; i++) if (part[i].p != j->in[i].p) arr_free(&part[i]);
    int kept = 0;
    for (int i = 0; i < j->out.spots.n; i++) {              /* the cut came from the margin too; the spots there do not count */
        i64 *row = j->out.spots.v + (size_t)i * (size_t)j->out.spots.cols;
        row[1] += lies.y0; row[2] += lies.x0;
        if (in_area(j->area, (double)row[1], (double)row[2])) memmove(j->out.spots.v + (size_t)kept++ * (size_t)j->out.spots.cols, row, sizeof(i64) * (size_t)j->out.spots.cols);
    }
    j->out.spots.n = kept;
    kept = 0;
    for (int i = 0; i < j->out.candidates; i++) {
        EngineCandidate c = j->out.all[i];
        c.y += (float)lies.y0; c.x += (float)lies.x0;
        if (in_area(j->area, c.y, c.x)) j->out.all[kept++] = c;
    }
    j->out.candidates = kept;
    j->peak = NEW(Peak, j->out.candidates + 1);
    for (int i = 0; i < j->out.candidates; i++) { const EngineCandidate *c = &j->out.all[i]; j->peak[i] = (Peak){ c->z, c->y, c->x, c->score }; }
    qsort(j->peak, (size_t)j->out.candidates, sizeof *j->peak, by_score);
    mem_free(j->out.all);
}
GlintAnswer tuning_glint(const Arr *stacks, int n, int target, Area area) {
    GlintJob j = { .area = area, .n = n, .target = target };
    for (int i = 0; i < n; i++) j.in[i] = stacks[i];
    glint_work(&j);
    GlintAnswer a = { NEW(Peak, j.out.spots.n + 1), j.out.spots.n, j.out.cut, j.out.no_valley };
    for (int i = 0; i < a.spots; i++) { const i64 *row = j.out.spots.v + (size_t)i * (size_t)j.out.spots.cols; a.spot[i] = (Peak){ (float)row[0], (float)row[1], (float)row[2], 1 }; }
    mem_free(j.peak); mem_free(j.out.spots.v);
    return a;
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
    m->glint = j->peak; m->candidates = j->out.candidates; m->cut = j->out.cut; m->pace = j->seconds / ((double)(j->area.y1 - j->area.y0) * (j->area.x1 - j->area.x0) / 1e6);
    stage_result(m->glint, m->candidates, m->cut);
    memcpy(m->scale, j->scale, sizeof m->scale);
    memcpy(m->radius, j->radius, sizeof m->radius);
    bool part = !all_of(j->in[0], j->area);
    if (j->out.no_valley && part) set_status(true, "Glint found no clear gap between spots and background here, so it kept almost nothing (%d spots). Take a larger area, with cells in it.", j->out.spots.n);
    else if (j->out.no_valley) set_status(true, "Glint found no clear gap between spots and background in %s, so it kept almost nothing (%d spots). Look at this channel by eye.", j->channel, j->out.spots.n);
    else set_status(false, "Glint found %d spot(s) in %s, cut %.3f set by the %d candidates of this %s (%s).", j->out.spots.n, j->channel, j->out.cut,
                    j->out.candidates, part ? "area" : "image", j->out.on_card ? "graphics card" : "processor");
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
static bool glint_stacks(void) {                            /* false: one is on its way */
    for (int i = 0; i < A.viewer->layers.n; i++) {
        Layer *l = A.viewer->layers.v[i];
        if (l->kind == LAYER_IMAGE && str_eq(l->group, "raw") && !str_eq(l->name, "DAPI") && viewer_stack_to_come(A.viewer, l)) return have_stack(l);
    }
    return true;
}
static void detect_glint(Rect *col, Layer *l) {
    area_row(col, l ? l->data : (Arr){0});
    Rect row = cut_top(col, ROW);
    bool run = ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED) || go_for_area(l) || press_now(1);
    if (l && run_now(run) && glint_stacks()) {
        GlintJob *j = calloc(1, sizeof *j);
        snprintf(j->channel, sizeof j->channel, "%s", channel_of(l));
        j->scale[0] = N.scale_z; j->scale[1] = j->scale[2] = N.scale_yx;
        j->radius[0] = N.radius_z; j->radius[1] = j->radius[2] = N.radius_yx;
        if (str_eq(j->channel, "DAPI")) { set_status(true, "DAPI is not a spot channel: choose a FISH channel."); free(j); }
        else if (!glint_inputs(j, j->channel)) { set_status(true, "Glint needs the raw z-stacks of the spot channels: read the image again (Read image tab) and do not remove its channels."); free(j); }
        else {
            j->area = area_now(j->in[0]);
            j->look = stage_start(true, j->channel, channel_color(j->channel), wider(j->area, MARGIN, j->in[0]));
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
        try_on_others(col, channel_of(l), true, 0);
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
/* an image of the pipeline: every channel starts at the threshold its spots were found with */
static void threshold_of(const char *channel) {
    if (!A.viewer->projections || str_eq(N.of, channel)) return;
    snprintf(N.of, sizeof N.of, "%s", channel);
    char *prefix = str_fmt("%s spots detected thr=", channel);
    double t;
    for (int i = 0; i < A.viewer->layers.n; i++) {
        const char *name = A.viewer->layers.v[i]->name;
        if (str_starts(name, prefix) && sscanf(name + strlen(prefix), "%lf", &t) == 1 && t > 0) N.threshold = N.threshold2 = t;
    }
    mem_free(prefix);
}
static void detect_start(Layer *l, double threshold) {
    if (N.scale_z <= 0 || N.scale_yx <= 0 || N.radius_z <= 0 || N.radius_yx <= 0) { set_status(true, "scale and spot radius must be above 0."); return; }
    char channel[48];
    snprintf(channel, sizeof channel, "%s", channel_of(l));
    const Meta *m = meta_of(channel);
    Layer *raw = viewer_find(A.viewer, channel);
    if (!have_stack(l)) return;
    DetectJob *j = calloc(1, sizeof *j);
    j->in = l->data; j->threshold = threshold; j->cmap = l->cmap;
    j->scale[0] = N.scale_z; j->scale[1] = j->scale[2] = N.scale_yx;
    j->radius[0] = N.radius_z; j->radius[1] = j->radius[2] = N.radius_yx;
    snprintf(j->channel, sizeof j->channel, "%s", channel);
    j->area = area_now(j->in);
    bool missing = m->filtered && m->filtered == l->data.p && !inside(j->area, m->done);
    if (raw && raw->kind == LAYER_IMAGE && raw->data.d > 1 && (missing || (N.again_drawn && l == raw))) filter_fill(&j->filter, raw);
    j->look = stage_start(false, j->channel, channel_color(j->channel), wider(j->area, MARGIN, j->in));
    app_job("Detecting spots\xe2\x80\xa6", detect_work, detect_done, j);
}
static void detect_tab(Rect *col) {
    static const char *const DETECTORS[] = { "LoG detection (standard)", "Glint (neural network)" };
    Rect choice = app_field(col, "detector");
    ui_combo(choice, "detector", DETECTORS, 2, &N.detector, 0);
    Layer *l = layer_row(col, "img layer", LAYER_IMAGE, false, &N.image);
    if (l) threshold_of(channel_of(l));
    if (N.detector == 1) { detect_glint(col, l); return; }
    area_row(col, l ? l->data : (Arr){0});
    slider_row(col, "threshold", "Spots are the local maxima of the LoG-filtered image above this value", &N.threshold, 0, 200, 1, 0);
    bool drawn = false;
    double scale[2] = { N.scale_z, N.scale_yx }, radius[2] = { N.radius_z, N.radius_yx };
    if (l) live_count(col, channel_of(l), N.threshold, 200, scale, radius);
    slider_row(col, "scale z", "Size of a voxel along z in nm", &N.scale_z, 0, 2000, 5, 1);
    slider_row(col, "scale yx", "Size of a pixel in nm", &N.scale_yx, 0, 2000, 5, 1);
    slider_row(col, "spot radius z", "Expected radius of a spot along z in nm", &N.radius_z, 0, 2000, 10, 1);
    slider_row(col, "spot radius yx", "Expected radius of a spot in the plane in nm", &N.radius_yx, 0, 2000, 10, 1);
    Rect row = cut_top(col, ROW);
    bool run = ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED) || (drawn = go_for_area(l));
    if (l && run_now(run)) { if (drawn) N.again_drawn = true; detect_start(l, N.threshold); }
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
    Layer *l = layer_row(col, "spots layer", LAYER_POINTS, false, &N.points);
    if (l) threshold_of(channel_of(l));
    slider_row(col, "threshold", "Keep the local maxima of the LoG-filtered image above this value", &N.threshold2, 0, 2000, 1, 0);
    if (l) live_count(col, channel_of(l), N.threshold2, 2000, NULL, NULL);
    Rect row = cut_top(col, ROW);
    bool run = ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED);
    if (l && run_now(run)) {
        const char *channel = channel_of(l);
        char *log_name = str_fmt("%s LoG filtered", channel), *max_name = str_fmt("%s local maxima", channel);
        Layer *lg = viewer_find(A.viewer, log_name), *mx = viewer_find(A.viewer, max_name);
        char *filtered = str_fmt("%s background filtered", channel);
        Layer *f = viewer_find(A.viewer, filtered);
        mem_free(filtered);
        if ((!lg || !mx) && f && A.viewer->projections) { N.threshold = N.threshold2; detect_start(f, N.threshold2); }      /* the pipeline does not keep these two: Detect makes them */
        else if (!lg || !mx) set_status(true, "Run Detect for %s first: its \"LoG filtered\" and \"local maxima\" layers are needed.", channel);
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
typedef struct { Arr in; Area area; Table spots; EngineDecompose out; double scale[3], radius[3], alpha, beta, gamma, threshold; char channel[48]; bool land; int oy, ox; } DecomposeJob;
static void move_rows(Table t, i64 y, i64 x) { for (int i = 0; i < t.n; i++) { i64 *row = t.v + (size_t)i * (size_t)t.cols; row[1] += y; row[2] += x; } }
static void decompose_work(void *ctx) {
    DecomposeJob *j = ctx;
    Area lies = wider(j->area, MARGIN, j->in);
    Arr part = cut_out(j->in, lies);
    move_rows(j->spots, -lies.y0, -lies.x0);
    j->out = engine_decompose(part, j->spots, j->scale, j->radius, j->alpha, j->beta, j->gamma, j->land);
    j->oy = lies.y0; j->ox = lies.x0;
    if (part.p != j->in.p) arr_free(&part);
    move_rows(j->out.spots, lies.y0, lies.x0);
    move_rows(j->out.regions, lies.y0, lies.x0);
}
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
    if (j->out.land) land_show(j->out.land, j->out.spots, j->out.regions, j->oy, j->ox, channel_color(j->channel));
    mem_free(regions); mem_free(name); mem_free(j->out.spots.v); mem_free(j->out.regions.v);
    free(j);
}
static void decompose_tab(Rect *col) {
    Layer *l = layer_row(col, "point layer", LAYER_POINTS, false, &N.points);
    slider_row(col, "alpha", "Intensity of one molecule as a fraction of the reference spot; lower = more molecules per dense region", &N.alpha, 0, 1, 0.05, 2);
    slider_row(col, "beta", "A dense region must be at least beta x the reference spot; lower = more regions", &N.beta, 0, 100, 0.5, 2);
    slider_row(col, "gamma", "Width of the denoising filter before the regions are found (x spot radius)", &N.gamma, 0, 10, 0.5, 2);
    Rect row = cut_top(col, ROW);
    bool run = ui_button(cut_left(&row, S(100)), "Run", l && !busy() ? UI_PRIMARY : UI_DISABLED);
    if (l && run_now(run)) {
        const char *channel = channel_of(l);
        Layer *raw = viewer_find(A.viewer, channel);
        Meta *m = meta_of(channel);
        if (m->scale[0] <= 0 && A.viewer->projections) {       /* spots of the pipeline, with its settings */
            const char *thr = strstr(l->name, "thr=");
            m->threshold = thr ? strtod(thr + 4, NULL) : 0;
            m->scale[0] = N.scale_z; m->scale[1] = m->scale[2] = N.scale_yx;
            m->radius[0] = N.radius_z; m->radius[1] = m->radius[2] = N.radius_yx;
        }
        if (!raw || raw->kind != LAYER_IMAGE) set_status(true, "The raw channel layer \"%s\" is needed for the decomposition.", channel);
        else if (m->scale[0] <= 0) set_status(true, "Run Detect for %s first (the decomposition uses its scale and spot radius).", channel);
        else if (have_stack(raw)) {
            DecomposeJob *j = calloc(1, sizeof *j);
            j->in = raw->data; j->alpha = N.alpha; j->beta = N.beta; j->gamma = N.gamma; j->threshold = m->threshold;
            memcpy(j->scale, m->scale, sizeof j->scale);
            memcpy(j->radius, m->radius, sizeof j->radius);
            snprintf(j->channel, sizeof j->channel, "%s", channel);
            j->spots.n = l->points.n; j->spots.cols = 3;
            j->spots.v = NEW(i64, (size_t)l->points.n * 3 + 1);
            for (int i = 0; i < l->points.n; i++) { j->spots.v[3 * i] = (i64)l->points.v[i].z; j->spots.v[3 * i + 1] = (i64)l->points.v[i].y; j->spots.v[3 * i + 2] = (i64)l->points.v[i].x; }
            j->area = area_now(j->in);
            for (int i = 0; i < j->spots.n; i++) if (!in_area(j->area, (double)j->spots.v[3 * i + 1], (double)j->spots.v[3 * i + 2])) j->area = whole_of(j->in);      /* spots of another run */
            j->land = ui_motion;
            land_end();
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
             "Gives \"<channel> dense regions\" (rings) and \"<channel> spots decomposed\" (dots).", false);
}

void tuning_panel(Rect r) {
    if (A.viewer->w > 0 && !A.viewer->projections) { A.viewer->voxel_z = N.scale_z; A.viewer->voxel_xy = N.scale_yx; }      /* for the 3D view */
    start_once();
    if (N.as != A.viewer->emptied && !busy()) { if (A.viewer->projections) of_pipeline(); else forget(); }
    if (N.again && (N.again_tab != A.sub[1] || N.again_as != A.viewer->emptied)) N.again = false;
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

/* --test-glint: Glint on the open image, then on three others, as with the buttons; true: ready, and the report tells how it went */
bool tuning_test_glint(Buf *report, bool *good) {
    static int stage;
    static double from;
    A.panel = 1; A.sub[1] = 2; N.detector = 1;
    if (busy() || press) return false;
    if (stage == 0) { if (!A.viewer->w) return false; stage = 1; press = 1; from = now(); return false; }
    const Meta *m = NULL;
    for (int i = 0; i < N.metas; i++) if (N.meta[i].glint) m = &N.meta[i];
    if (stage == 1) {
        if (!m) { buf_fmt(report, "Glint did not run: %s\n", N.status); *good = false; return true; }
        buf_fmt(report, "%s, %d x %d pixels: %s\n  %.1f s with drawing, Glint itself %.1f s per megapixel\n", path_name(N.vsi), A.viewer->h, A.viewer->w, N.status, now() - from, m->pace);
        stage = 2; press = 2; from = now();
        return false;
    }
    if (!check_ready()) return false;
    *good = check_report(report);
    buf_fmt(report, "all of them together: %.1f s\n", now() - from);
    return true;
}
