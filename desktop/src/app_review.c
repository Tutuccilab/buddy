/* app_review.c - the "Correct images" panel: Images | Buds | Layers.
   Ports of the plugin's _reader.py (which files of an image folder become which layers, the display limits),
   _review.py (open / save an image, previous / next), _bud_links.py (a line from each bud to its mother),
   _bud_widget.py (apply the lines the user drew) and _layer_groups.py (show / hide groups of layers). */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "imgproc.h"
#include "cells.h"
#include "marks.h"

#define CELLS "DIC masks"
#define BUDS "bud masks"
#define LINKS "bud \xe2\x86\x92 mother links"
#define LINK_RED 0xffff5348                                  /* the red of the buds, a little lighter: a fine line that still reads on DIC */
#define DRAWN "draw bud \xe2\x86\x94 mother lines"
static const char *const GROUPS[] = { "images", "raw", "filtered", "spots", "masks", "cellcycle" };

static struct {
    EngineImages images;
    int current;                   /* index in images, -1: none open */
    bool *saved;                   /* saved in this session */
    char folder[2048], stem[300], title[400], status[1500], bud_status[1200];
    bool status_bad, loading, max_project, started;
    long saved_edits;
    bool type_on[6];
    struct { char name[48]; bool on; } channel[24];
    int channels;
    /* the result of a step, shown by itself */
    bool want, showing, check, browsed;     /* want: to be opened; showing: the open image is one; check: step 4 was asked while it was loading;
                                      browsed: the user looked at another one than the last */
    char want_stem[300];
    long shown_as;
} R;

static void set_status(bool bad, const char *fmt, ...) PRINTF(2, 3);
static void set_status(bool bad, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(R.status, sizeof R.status, fmt, a);
    va_end(a);
    R.status_bad = bad;
    ui_refresh();
}
static void start_once(void) {
    if (R.started) return;
    R.started = true; R.current = -1; R.max_project = true;
    for (int i = 0; i < 6; i++) R.type_on[i] = i != 1;          /* raw channels start hidden */
    snprintf(R.status, sizeof R.status, "Choose a config file, or open one image folder.");
}

/* ================================================================================== layer groups */
static int group_index(const Layer *l) {
    for (int i = 0; i < 6; i++) if (str_eq(l->group, GROUPS[i])) return i;
    /* a layer made in another way: guessed from its name */
    char name[200];
    snprintf(name, sizeof name, "%s", l->name);
    for (char *p = name; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    if (strstr(name, "cell cycle")) return 5;
    if (strstr(name, "mask") || strstr(name, "bud") || strstr(name, "link") || strstr(name, "potential")) return 4;
    if (strstr(name, "spots") || strstr(name, "dense regions") || strstr(name, "local maxima")) return 3;
    if (strstr(name, "filtered")) return 2;
    if (str_eq(name, "dic") || str_eq(name, "dapi")) return 0;
    return l->kind == LAYER_IMAGE ? 1 : -1;
}
static int channel_index(const Layer *l) {
    for (int i = 0; i < R.channels; i++) if (*l->channel && str_eq(R.channel[i].name, l->channel)) return i;
    return -1;
}
static bool group_visible(const Layer *l) {
    int g = group_index(l), c = channel_index(l);
    return (g < 0 || R.type_on[g]) && (c < 0 || R.channel[c].on);
}
static void group_toggled(bool by_channel, int key, bool on) {
    Viewer *v = A.viewer;
    for (int i = 0; i < v->layers.n; i++) {
        Layer *l = v->layers.v[i];
        if ((by_channel ? channel_index(l) : group_index(l)) != key) continue;
        if (!on) { if (l->wanted < 0) l->wanted = l->visible; l->visible = false; }
        else if (group_visible(l)) { l->visible = l->wanted < 0 ? true : l->wanted; l->wanted = -1; }   /* as it was before hiding */
    }
    viewer_changed(v);
}
/* a layer arrives: in an unticked group it stays hidden for now */
static void group_arrived(Layer *l) {
    if (*l->channel && !str_eq(l->channel, "DAPI") && channel_index(l) < 0 && R.channels < COUNT(R.channel)) {
        snprintf(R.channel[R.channels].name, sizeof R.channel[0].name, "%s", l->channel);
        R.channel[R.channels++].on = true;
    }
    if (group_visible(l)) l->wanted = -1;
    else { l->wanted = l->visible; l->visible = false; }
}
/* The boxes of the groups in the layer list (viewer.h): a group that is unticked stays hidden when the next image opens.
   List groups: 0 masks and buds (+ cell-cycle phases), 1 spots, 2 filtered, 3 raw, 4 images. */
static const int LIST_TO_TYPE[5][2] = { { 4, 5 }, { 3, -1 }, { 2, -1 }, { 1, -1 }, { 0, -1 } };
static bool list_group_shown(int g) { return g < 0 || g >= 5 || R.type_on[LIST_TO_TYPE[g][0]]; }
static void list_group_show(int g, bool on) {
    if (g < 0 || g >= 5) return;
    for (int k = 0; k < 2; k++) if (LIST_TO_TYPE[g][k] >= 0) { R.type_on[LIST_TO_TYPE[g][k]] = on; group_toggled(false, LIST_TO_TYPE[g][k], on); }
}
/* the rows of the channels in the list: off hides every layer of that channel, also in the images opened after this one */
static int channel_named(const char *name) { for (int i = 0; i < R.channels; i++) if (str_eq(R.channel[i].name, name)) return i; return -1; }
static bool list_channel_shown(const char *name) { int c = channel_named(name); return c < 0 || R.channel[c].on; }
static void list_channel_show(const char *name, bool on) {
    int c = channel_named(name);
    if (c < 0 && R.channels < COUNT(R.channel)) { c = R.channels++; snprintf(R.channel[c].name, sizeof R.channel[0].name, "%s", name); }
    if (c < 0) return;
    R.channel[c].on = on;
    group_toggled(true, c, on);
}
/* What to see of all channels together, one button each above the list: their spots, the filtered and the raw images. */
void review_channel_buttons(Rect *col) {
    static const struct { const char *label, *tip; int type; } what[3] = {
        { "spots", "Show or hide the spots of all channels", 3 }, { "filtered", "Show or hide the filtered images (background removed) of all channels", 2 },
        { "raw", "Show or hide the raw images of all channels", 1 } };
    Viewer *v = A.viewer;
    bool here[3] = {0};
    int n = 0;
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < v->layers.n && !here[k]; i++) here[k] = channel_index(v->layers.v[i]) >= 0 && group_index(v->layers.v[i]) == what[k].type;
        n += here[k];
    }
    if (n < 2 || A.panel != 2) return;
    Rect row = cut_top(col, S(24));
    cut_top(col, S(6));
    int gap = S(4), w = (row.w - gap * (n - 1)) / n;
    for (int k = 0; k < 3; k++) {
        if (!here[k]) continue;
        Rect b = cut_left(&row, w);
        cut_left(&row, gap);
        int t = what[k].type;
        if (ui_button(b, what[k].label, R.type_on[t] ? UI_ON : 0)) {
            R.type_on[t] = !R.type_on[t];
            group_toggled(false, t, R.type_on[t]);
            /* switching on shows all of them, also those that were hidden one by one */
            for (int i = 0; R.type_on[t] && i < v->layers.n; i++) {
                Layer *l = v->layers.v[i];
                if (group_index(l) == t && group_visible(l)) { l->visible = true; l->wanted = -1; }
            }
        }
        ui_tooltip(b, what[k].tip);
    }
}

/* ================================================================================== bud -> mother links */
typedef struct { i32 label; int count; } Tally;
typedef struct { Tally *v; int n, cap; } Tallies;
static void tally(Tallies *t, i32 label) {
    for (int i = 0; i < t->n; i++) if (t->v[i].label == label) { t->v[i].count++; return; }
    Tally x = { label, 1 };
    PUSH(*t, x);
}
static const i32 *cells_of(Layer *l) { return l && l->kind == LAYER_LABELS && l->data.type == I32 && l->data.d == 1 ? l->data.p : NULL; }
static const u8 *buds_of(Layer *l) { return l && l->kind == LAYER_LABELS && l->data.type == U8 && l->data.d == 1 ? l->data.p : NULL; }

/* The painted buds: connected (side by side) pixels with label 1 on the same cell, in reading order. Only the runs of
   painted pixels are looked at, so that a click is answered at once on a full field too. */
typedef struct { i32 cell; double y, x; int n, y0, x0, y1, x1; } BudPart;
typedef struct { BudPart *v; int n, cap; } BudParts;
static int root_of(int *up, int i) { while (up[i] != i) { up[i] = up[up[i]]; i = up[i]; } return i; }
static BudParts bud_parts(const i32 *cells, const u8 *buds, int h, int w) {
    typedef struct { int y, a, b; i32 cell; } Run;
    struct { Run *v; int n, cap; } run = {0};
    struct { int *v; int n, cap; } up = {0};
    int above = 0, row = 0;                                    /* the runs of the line above start here, those of this line there */
    for (int y = 0; y < h; y++) {
        const u8 *p = buds + (size_t)y * (size_t)w;
        const i32 *c = cells + (size_t)y * (size_t)w;
        above = row; row = run.n;
        if (above < row && run.v[above].y != y - 1) above = row;
        int k = above, end = row;
        for (int x = 0; x < w;) {
            const u8 *hit = memchr(p + x, BUD, (size_t)(w - x));
            if (!hit) break;
            int a = (int)(hit - p), b = a + 1;
            while (b < w && p[b] == BUD && c[b] == c[a]) b++;
            Run r = { y, a, b, c[a] };
            int me = run.n;
            PUSH(run, r); PUSH(up, me);
            while (k < end && run.v[k].b <= a) k++;
            for (int q = k; q < end && run.v[q].a < b; q++) if (run.v[q].cell == r.cell) {
                int s = root_of(up.v, q), t = root_of(up.v, me);
                if (s < t) up.v[t] = s; else up.v[s] = t;     /* the first run of a bud stays its root */
            }
            x = b;
        }
    }
    BudParts out = {0};
    int *number = NEW(int, run.n + 1);
    for (int i = 0; i < run.n; i++) {
        const Run *r = &run.v[i];
        int root = root_of(up.v, i), len = r->b - r->a;
        if (root == i) { BudPart q = { .cell = MAX(r->cell, 0), .y0 = h, .x0 = w }; number[i] = out.n; PUSH(out, q); }
        BudPart *q = &out.v[number[root]];
        q->y += (double)r->y * len; q->x += (double)(r->a + r->b - 1) * len / 2; q->n += len;
        q->y0 = MIN(q->y0, r->y); q->x0 = MIN(q->x0, r->a); q->y1 = MAX(q->y1, r->y + 1); q->x1 = MAX(q->x1, r->b);
    }
    mem_free(number); mem_free(run.v); mem_free(up.v);
    return out;
}
/* Redraw the links from the current cell and bud masks: a red line + dot from each mother to its bud, a white
   circle around a bud without a mother. */
static void update_links(Viewer *v, int *pairs_out, int *orphans_out) {
    Layer *cl = viewer_find(v, CELLS), *bl = viewer_find(v, BUDS);
    const i32 *cells = cells_of(cl);
    const u8 *buds = buds_of(bl);
    int pairs = 0, orphans = 0;
    if (pairs_out) *pairs_out = 0;
    if (orphans_out) *orphans_out = 0;
    if (!cells || !buds || cl->data.h != bl->data.h || cl->data.w != bl->data.w) return;
    int h = cl->data.h, w = cl->data.w;
    Layer *links = viewer_find(v, LINKS);
    if (!links) {
        links = viewer_add_shapes(v, LINKS);
        links->lit = 0;
        snprintf(links->group, sizeof links->group, "masks");
        viewer_move_after(v, links, bl);
        group_arrived(links);
    }
    /* links that were not there before grow from the mother to the bud */
    int n_old = links->shapes.n;
    VShape *old = NEW(VShape, n_old + 1);
    if (n_old) memcpy(old, links->shapes.v, sizeof(VShape) * (size_t)n_old);
    viewer_shapes_clear(links);
    const Cells *cs = cells_of_view(v);
    BudParts parts = bud_parts(cells, buds, h, w);
    for (int k = 0; k < parts.n; k++) {
        BudPart *q = &parts.v[k];
        const Cell *mother = cell_find(cs, q->cell);
        double by = q->y / q->n, bx = q->x / q->n;
        if (mother && mother->area > mother->bud_area) {
            viewer_shape(links, SHAPE_LINE, mother->cy, mother->cx, by, bx, LINK_RED, 0, 1);
            viewer_shape(links, SHAPE_ELLIPSE, by - 2, bx - 2, by + 2, bx + 2, LINK_RED, LINK_RED, 1);
            pairs++;
        } else {
            viewer_shape(links, SHAPE_ELLIPSE, q->y0 - 4, q->x0 - 4, q->y1 + 4, q->x1 + 4, 0xffffffff, 0, 2);
            orphans++;
        }
    }
    mem_free(parts.v);
    for (int i = 0; i < links->shapes.n; i++) {
        VShape *s = &links->shapes.v[i];
        bool there = false;
        for (int k = 0; k < n_old && !there; k++) there = fabsf(old[k].y1 - s->y1) < 1.5f && fabsf(old[k].x1 - s->x1) < 1.5f && old[k].kind == s->kind && old[k].edge == s->edge;
        if (!there) s->born = now();
    }
    mem_free(old);
    if (pairs_out) *pairs_out = pairs;
    if (orphans_out) *orphans_out = orphans;
}

/* an undo or redo gave the cells back: the links follow */
static void undone(void) {
    if (!viewer_find(A.viewer, LINKS)) return;
    int pairs, orphans;
    update_links(A.viewer, &pairs, &orphans);
    snprintf(R.bud_status, sizeof R.bud_status, "%d bud(s) linked to a mother, %d without mother.", pairs, orphans);
}

/* the yellow boxes around small cells are suggestions; redrawn only when that layer is there */
static void update_potential_buds(Viewer *v, const i32 *cells, int h, int w) {
    Layer *l = viewer_find(v, "potential buds");
    if (!l) return;
    viewer_shapes_clear(l);
    Regions regions = region_props(cells, h, w, false);
    double *areas = NEW(double, regions.n + 1);
    for (int i = 0; i < regions.n; i++) areas[i] = regions.v[i].area;
    double median = regions.n ? median_f64(areas, (size_t)regions.n) : 0;
    for (int i = 0; i < regions.n; i++) {
        Region *r = &regions.v[i];
        if (r->area < 0.5 * median) viewer_shape(l, SHAPE_BOX, r->y0, r->x0, r->y1, r->x1, 0xffffff00, 0, 2);
    }
    mem_free(areas); mem_free(regions.v);
}

/* ================================================================================== apply the drawn lines */
static i32 at_i32(const i32 *a, int h, int w, double y, double x) {
    i64 yy = round_even(y), xx = round_even(x);
    return yy >= 0 && yy < h && xx >= 0 && xx < w ? a[(size_t)yy * (size_t)w + (size_t)xx] : 0;
}
static int count_of(const i32 *a, size_t n, i32 label) { int c = 0; for (size_t i = 0; i < n; i++) c += a[i] == label; return c; }

/* _bud_widget.apply_drawn_lines: see the text of the Buds tab for what a line does. Returns the summary. */
static char *apply_drawn_lines(Viewer *v) {
    Layer *cl = viewer_find(v, CELLS), *bl = viewer_find(v, BUDS), *lines = v->lines;
    int pairs = 0, orphans = 0;
    if (!cells_of(cl)) return str_dup("No labels layer named '" CELLS "'.");
    if (!lines || !lines->shapes.n) {
        update_links(v, &pairs, &orphans);
        return str_fmt("No lines drawn. %d bud(s) linked to a mother, %d without mother.", pairs, orphans);
    }
    int h = cl->data.h, w = cl->data.w;
    size_t n = (size_t)h * (size_t)w;
    bool have_buds = buds_of(bl) && bl->data.h == h && bl->data.w == w;
    i32 *dic = NEW_RAW(i32, n), *bud_cc = NEW(i32, n);
    u8 *bud = NEW(u8, n), *is_bud = NEW(u8, n);
    memcpy(dic, cl->data.p, sizeof(i32) * n);
    if (have_buds) { memcpy(bud, bl->data.p, n); for (size_t i = 0; i < n; i++) is_bud[i] = bud[i] == BUD; label_mask(is_bud, 1, h, w, false, bud_cc); }
    int merged = 0, created = 0, moved = 0, linked_before = 0;
    Buf problems = {0};
    for (int k = 0; k < lines->shapes.n; k++) {
        VShape *s = &lines->shapes.v[k];
        double ey[2] = { s->y0, s->y1 }, ex[2] = { s->x0, s->x1 };
        i32 on_bud[2], on_cell[2];
        for (int e = 0; e < 2; e++) { on_bud[e] = at_i32(bud_cc, h, w, ey[e], ex[e]); on_cell[e] = at_i32(dic, h, w, ey[e], ex[e]); }
        if ((on_bud[0] > 0) != (on_bud[1] > 0)) {
            /* one end on a painted bud (the bud), the other end on the mother */
            int e = on_bud[0] > 0 ? 0 : 1;
            i32 mother = on_cell[1 - e], region = on_bud[e];
            if (!mother) { buf_fmt(&problems, "\nline %d: the mother end is not on a cell", k + 1); continue; }
            bool changed = false, did_move = false;
            /* the bud's own cells (any cell lying mostly, > 50 %, under the painted bud) are merged into the mother */
            Tallies under = {0};
            for (size_t i = 0; i < n; i++) if (bud_cc[i] == region) tally(&under, dic[i]);
            struct { i32 *v; int n, cap; } own = {0};
            for (int i = 0; i < under.n; i++) if (under.v[i].count > 0.5 * count_of(dic, n, under.v[i].label)) PUSH(own, under.v[i].label);
            bool old_is_own = false;
            i32 old = on_cell[e];
            for (int i = 0; i < own.n; i++) {
                if (own.v[i] == old) old_is_own = true;
                if (own.v[i] == 0 || own.v[i] == mother) continue;
                for (size_t q = 0; q < n; q++) if (dic[q] == own.v[i]) dic[q] = mother;
                changed = true;
            }
            /* the bud belongs to another cell already (a mother with this bud): cut the painted bud out of that cell and
               give it to the mother at the other end of the line */
            if (old != 0 && old != mother && !old_is_own)
                for (size_t q = 0; q < n; q++) if (bud_cc[q] == region && dic[q] == old) { dic[q] = mother; changed = did_move = true; }
            /* painted pixels outside any cell become part of the mother */
            for (size_t q = 0; q < n; q++) if (bud_cc[q] == region && dic[q] == 0) { dic[q] = mother; changed = true; }
            /* paint that spilled onto other cells is not part of this bud: give it back to those cells */
            if (have_buds) {
                Tallies rest = {0};
                for (size_t q = 0; q < n; q++) if (bud_cc[q] == region && dic[q] != 0 && dic[q] != mother) tally(&rest, dic[q]);
                for (int i = 0; i < rest.n; i++) {
                    i32 lab = rest.v[i].label;
                    bool has_mother = false;
                    for (size_t q = 0; q < n && !has_mother; q++) has_mother = dic[q] == lab && bud_cc[q] != region && bud[q] == BUD_MOTHER;
                    for (size_t q = 0; q < n; q++) if (bud_cc[q] == region && dic[q] == lab) bud[q] = has_mother ? BUD_MOTHER : BUD_BACKGROUND;
                }
                mem_free(rest.v);
            }
            if (did_move) moved++; else if (changed) created++; else linked_before++;
            mem_free(under.v); mem_free(own.v);
        } else if (!on_bud[0] && !on_bud[1] && on_cell[0] > 0 && on_cell[1] > 0 && on_cell[0] != on_cell[1]) {
            /* both ends on cells, no painted bud: the smaller cell is the bud, merged into the larger */
            i32 a = on_cell[0], b = on_cell[1];
            bool a_bud = count_of(dic, n, a) <= count_of(dic, n, b);
            i32 small = a_bud ? a : b, mother = a_bud ? b : a;
            for (size_t q = 0; q < n; q++) if (dic[q] == small) { dic[q] = mother; if (have_buds) bud[q] = BUD; }
            merged++;
        } else if (on_bud[0] > 0 && on_bud[1] > 0) buf_fmt(&problems, "\nline %d: both ends are on a painted bud - end one line on the mother", k + 1);
        else buf_fmt(&problems, "\nline %d: needs one end on the bud (painted, or its own cell) and one on the mother", k + 1);
    }
    viewer_group_begin(v);
    viewer_replace(v, cl, dic);
    if (have_buds) viewer_replace(v, bl, bud);
    viewer_group_end(v);
    viewer_lines_clear(v);
    v->edits++;
    update_potential_buds(v, dic, h, w);
    update_links(v, &pairs, &orphans);
    Buf t = {0};
    buf_fmt(&t, "Merged %d cell(s), added %d painted bud(s)", merged, created);
    if (moved) buf_fmt(&t, ", moved %d bud(s) to another mother", moved);
    if (linked_before) buf_fmt(&t, ", %d already linked", linked_before);
    buf_fmt(&t, ". %d bud(s) linked, %d without mother.%s", pairs, orphans, problems.v ? problems.v : "");
    mem_free(dic); mem_free(bud_cc); mem_free(bud); mem_free(is_bud); mem_free(problems.v);
    return t.v;
}

/* ================================================================================== reading an image folder */
/* Automatic contrast (display only). What each kind of picture opens with:
     DIC       a little dark, so that the colours of the channels show on top of it
     DAPI      the haze in the cells dark, the nuclei bright; taken from the maximum projection, so that it also fits the planes
     FISH      low: the glow of the cell right around the spots, so that the cells are dark; high: the brightness of the spots.
               Without detected spots (a raw image in Spot tuning): the same from spots looked for roughly, see
               limits_from_blocks; percentiles far up in the picture when that finds too few.
   shown: the limits; full: the range of the sliders. */
static double spot_surround(Arr a, i64 z, i64 y, i64 x) {
    double v[200];
    int n = 0;
    for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) {
        int d = dy * dy + dx * dx;
        if (d < 16 || d > 49) continue;
        i64 yy = CLAMP(y + dy, 0, a.h - 1), xx = CLAMP(x + dx, 0, a.w - 1);
        v[n++] = arr_get(a, ((size_t)z * (size_t)a.h + (size_t)yy) * (size_t)a.w + (size_t)xx);
    }
    return quantile_f64(v, (size_t)n, 0.25);
}
/* A FISH picture without detected spots (a raw image in Spot tuning): the spots are looked for roughly, so that the
   limits come out as they do with detected spots. The picture is cut into blocks of 12 x 12 pixels of its maximum
   projection; a block holds a spot when its brightest pixel stands out from the middle value of the block far more
   than it does in most blocks. low: the glow around those spots (in the plane of the spot), high: their brightness. */
static int by_double(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double block_middle(Arr a, int z, int y0, int x0, int size) {
    double v[256];
    int n = 0;
    for (int y = y0; y < y0 + size; y++) for (int x = x0; x < x0 + size; x++) v[n++] = arr_get(a, ((size_t)z * (size_t)a.h + (size_t)y) * (size_t)a.w + (size_t)x);
    qsort(v, (size_t)n, sizeof(double), by_double);
    return v[n / 2];
}
static bool limits_from_blocks(Arr a, double *low, double *high) {
    enum { B = 12 };
    int bh = a.h / B, bw = a.w / B, blocks = bh * bw;
    if (blocks < 64) return false;
    size_t plane = (size_t)a.h * (size_t)a.w;
    double *peak = NEW(double, blocks), *stand = NEW(double, blocks), *sorted = NEW(double, blocks);
    int *peak_z = NEW(int, blocks);
    for (int i = 0; i < blocks; i++) peak[i] = -1e300;
    for (int z = 0; z < a.d; z++) {
        if (a.type == U16) {                                  /* the usual case, without a call per pixel */
            const u16 *p = (const u16 *)a.p + (size_t)z * plane;
            for (int by = 0; by < bh; by++) for (int y = by * B; y < by * B + B; y++) {
                const u16 *row = p + (size_t)y * (size_t)a.w;
                for (int bx = 0; bx < bw; bx++) {
                    u16 top = 0;
                    for (int x = bx * B; x < bx * B + B; x++) if (row[x] > top) top = row[x];
                    int i = by * bw + bx;
                    if (top > peak[i]) { peak[i] = top; peak_z[i] = z; }
                }
            }
        } else for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) for (int y = by * B; y < by * B + B; y++) for (int x = bx * B; x < bx * B + B; x++) {
            double v = arr_get(a, (size_t)z * plane + (size_t)y * (size_t)a.w + (size_t)x);
            int i = by * bw + bx;
            if (v > peak[i]) { peak[i] = v; peak_z[i] = z; }
        }
    }
    double *middle = NEW(double, blocks);
    for (int i = 0; i < blocks; i++) {
        middle[i] = block_middle(a, peak_z[i], i / bw * B, i % bw * B, B);
        stand[i] = sorted[i] = peak[i] - middle[i];
    }
    /* how far the brightest pixel stands out in an ordinary block (noise), and how much that varies */
    double usual = quantile_f64(sorted, (size_t)blocks, 0.5);
    for (int i = 0; i < blocks; i++) sorted[i] = fabs(stand[i] - usual);
    double spread = 1.4826 * quantile_f64(sorted, (size_t)blocks, 0.5);
    double needed = usual + 6 * MAX(spread, 1e-9);
    int n = 0;
    double *values = NEW(double, blocks), *around = NEW(double, blocks);
    for (int i = 0; i < blocks; i++) if (stand[i] > needed) { values[n] = peak[i]; around[n++] = middle[i]; }
    bool ok = n >= 10;
    if (ok) {
        double glow = quantile_f64(around, (size_t)n, 0.85), glow_mid = quantile_f64(around, (size_t)n, 0.5);
        double bright = quantile_f64(values, (size_t)n, 0.9), mid = quantile_f64(values, (size_t)n, 0.5);
        *high = MAX(bright, glow + (mid - glow_mid));
        *low = glow;
        ok = *high > *low;
    }
    mem_free(peak); mem_free(stand); mem_free(sorted); mem_free(peak_z); mem_free(middle); mem_free(values); mem_free(around);
    return ok;
}
bool app_auto_contrast(Arr a, const char *kind, const char *spots_file, double shown[2], double full[2]) {
    bool dic = str_eq(kind, "dic"), dapi = str_eq(kind, "dapi"), raw = str_eq(kind, "raw"), filtered = str_eq(kind, "filtered");
    size_t count = arr_count(a);
    if (!(dic || dapi || raw || filtered) || !count) return false;
    bool stack = a.d > 1;
    double mn = 1e300, mx = -1e300;
    const u16 *fast = a.type == U16 ? (const u16 *)a.p : NULL;              /* the usual case, without a call per pixel */
    if (fast) {
        u16 lo = 65535, hi = 0;
        for (size_t i = 0; i < count; i++) { u16 v = fast[i]; if (v < lo) lo = v; if (v > hi) hi = v; }
        mn = lo; mx = hi;
    } else for (size_t i = 0; i < count; i++) { double v = arr_get(a, i); if (v < mn) mn = v; if (v > mx) mx = v; }
    if (!(mx > mn)) return false;
    full[0] = mn; full[1] = mx;
    double low, high;
    struct { double *v; int n, cap; } sample = {0};
    if (dic || dapi) {
        /* about a million pixels of the picture; of a stack its maximum projection */
        int step = (int)MAX(1, round_even(sqrt((double)a.h * (double)a.w / 1e6)));
        for (int y = 0; y < a.h; y += step) for (int x = 0; x < a.w; x += step) {
            double top = -1e300;
            size_t at = (size_t)y * (size_t)a.w + (size_t)x, plane = (size_t)a.h * (size_t)a.w;
            if (fast) for (int z = 0; z < a.d; z++) top = MAX(top, (double)fast[(size_t)z * plane + at]);
            else for (int z = 0; z < a.d; z++) top = MAX(top, arr_get(a, (size_t)z * plane + at));
            PUSH(sample, top);
        }
        if (dic) {
            low = quantile_f64(sample.v, (size_t)sample.n, 0.005);
            high = low + (quantile_f64(sample.v, (size_t)sample.n, 0.995) - low) * 1.7;
            full[1] = MAX(mx, high);
        } else {
            double haze = quantile_f64(sample.v, (size_t)sample.n, 0.5);
            high = quantile_f64(sample.v, (size_t)sample.n, 0.997);
            low = haze + (high - haze) * 0.2;
        }
        mem_free(sample.v);
        if (!(high > low)) return false;
        shown[0] = MAX(low, mn); shown[1] = high;
        return true;
    }
    int ndim = stack ? 3 : 2;
    int step = (int)MAX(1, round_even(pow((double)count / 2e6, 1.0 / ndim)));                  /* ~2 million pixels are enough */
    for (int z = 0; z < a.d; z += stack ? step : 1) for (int y = 0; y < a.h; y += step) for (int x = 0; x < a.w; x += step)
        PUSH(sample, arr_get(a, ((size_t)z * (size_t)a.h + (size_t)y) * (size_t)a.w + (size_t)x));
    /* napari-buddy's low limits: raw, filtered; z-stack, 2D */
    static const double floor_low[2][2] = { { 99, 97 }, { 99, 90 } }, no_spots_high[2] = { 99.99, 99.9 };
    double pct_low = quantile_f64(sample.v, (size_t)sample.n, floor_low[filtered][stack ? 0 : 1] / 100);
    bool have = false;
    low = pct_low; high = 0;
    if (spots_file && file_exists(spots_file)) {
        Table spots = npy_read(spots_file);
        if (spots.n >= 10 && spots.cols >= 3) {
            int take = MIN(spots.n, 3000), every = spots.n / take;
            double *values = NEW(double, take), *around = NEW(double, take);
            for (int i = 0; i < take; i++) {
                const i64 *row = spots.v + (size_t)(i * every) * (size_t)spots.cols;
                i64 z = stack ? CLAMP(row[0], 0, a.d - 1) : 0, y = CLAMP(row[1], 0, a.h - 1), x = CLAMP(row[2], 0, a.w - 1);
                values[i] = arr_get(a, ((size_t)z * (size_t)a.h + (size_t)y) * (size_t)a.w + (size_t)x);
                around[i] = spot_surround(a, z, y, x);
            }
            double glow = quantile_f64(around, (size_t)take, 0.85), glow_mid = quantile_f64(around, (size_t)take, 0.5);
            double bright = quantile_f64(values, (size_t)take, 0.9), mid = quantile_f64(values, (size_t)take, 0.5);
            high = MAX(bright, glow + (mid - glow_mid));
            low = glow;
            /* the filtered picture has no glow left, only noise: that stays dark too, but never at the cost of the spots */
            if (filtered) low = MIN(MAX(low, pct_low), glow + 0.4 * (high - glow));
            have = high > low;
            mem_free(values); mem_free(around);
        }
        mem_free(spots.v);
    }
    if (!have && raw) have = limits_from_blocks(a, &low, &high);
    if (!have) { low = pct_low; high = quantile_f64(sample.v, (size_t)sample.n, no_spots_high[stack ? 0 : 1] / 100); }
    mem_free(sample.v);
    low = MAX(low, mn);
    high = MIN(MAX(high, low + 1), mx);
    shown[0] = low; shown[1] = high;
    return true;
}
static void apply_limits(Layer *l, const char *kind, const char *spots_file) {
    double shown[2], full[2];
    if (app_auto_contrast(l->data, kind, spots_file, shown, full)) {
        l->range_lo = full[0]; l->range_hi = full[1];
        l->lo = l->auto_lo = shown[0]; l->hi = l->auto_hi = shown[1];
    }
}
/* A z-stack as its maximum projection, from projections/<name>_max.tif (written by buddy, or made here the first time
   and saved for the next). Remade when the stack is newer than the saved projection. */
static Arr read_projection(const char *file) {
    TiffInfo info = tiff_info(file);
    if (info.planes <= 1) return tiff_read(file);
    char *dir = path_dir(file), *stem = path_stem(file), *folder = path_join(dir, "projections"), *name = str_fmt("%s_max.tif", stem);
    char *cache = path_join(folder, name);
    Arr out;
    if (file_exists(cache) && plat_file_time(cache) >= plat_file_time(file)) out = tiff_read(cache);
    else {
        out = tiff_read_max(file);
        Guard g;
        if (TRY(&g)) { make_dirs(folder); tiff_write(cache, out, NULL); guard_ok(&g); }      /* a folder that cannot be written: just not saved */
    }
    mem_free(dir); mem_free(stem); mem_free(folder); mem_free(name); mem_free(cache);
    return out;
}

typedef struct {
    char folder[2048], stem[300], cfg[2048];
    int index;
    Viewer *nv;                    /* the layers, made in the background */
    char summary[1200];
    bool result;                   /* opened by itself after a step, see review_show_result */
} Load;
static void still_wanted(const Load *L) { check_cancel(); if (L->result && pipeline_running()) fail("the next step has started"); }

static char *in_folder(const char *folder, const char *name) { return path_join(folder, name); }
static const char *prefer(const char *folder, const char *const *names, int n, char **path) {
    for (int i = 0; i < n; i++) {
        char *p = in_folder(folder, names[i]);
        if (file_exists(p) || i == n - 1) { *path = p; return names[i]; }
        mem_free(p);
    }
    return NULL;
}
static Layer *add_image(Load *L, const char *file, const char *name, const char *colormap, const char *group, const char *channel, bool visible) {
    if (!file_exists(file)) return NULL;
    still_wanted(L);
    Arr data = read_projection(file);
    Layer *l = viewer_add_image(L->nv, name, data, colormap);
    snprintf(l->group, sizeof l->group, "%s", group);
    if (channel) snprintf(l->channel, sizeof l->channel, "%s", channel);
    l->visible = visible;
    char *spots = channel ? str_fmt("%s/%s_spots.npy", L->folder, channel) : NULL;
    apply_limits(l, str_eq(name, "DIC") ? "dic" : str_eq(name, "DAPI") ? "dapi" : group, spots);
    mem_free(spots);
    return l;
}
static Layer *add_labels(Load *L, Arr data, const char *name, LabelColors colors, bool visible, double opacity, Blend blend) {
    PType type = data.type;
    if (data.d != 1) { Arr one = max_project(data); arr_free(&data); data = one; }
    if (colors == COLORS_BUDS && data.type != U8) { Arr c = arr_to(data, U8); arr_free(&data); data = c; }
    if (colors != COLORS_BUDS && data.type != I32) { Arr c = arr_to(data, I32); arr_free(&data); data = c; }
    Layer *l = viewer_add_labels(L->nv, name, data, colors);
    l->file_type = type;
    snprintf(l->group, sizeof l->group, "masks");
    l->visible = visible; l->opacity = opacity; l->blend = blend; l->editable = true;
    return l;
}
/* in_cell / outside: the two shades of the channel's colour; without cells every spot gets in_cell */
static void add_spots(Load *L, const char *file, const char *name, const char *channel, const Layer *cells, Symbol symbol, Color in_cell, Color outside, bool quiet) {
    if (!file_exists(file)) return;
    still_wanted(L);
    Table t = npy_read(file);
    if (t.cols != 3 && t.cols != 5 && t.cols != 6) fail("%s: unexpected number of columns (%d)", path_name(file), t.cols);
    Layer *l = viewer_add_points(L->nv, name, symbol);
    snprintf(l->group, sizeof l->group, "spots");
    snprintf(l->channel, sizeof l->channel, "%s", channel);
    l->opacity = symbol == SYM_DOT ? 0.95 : 0.55;              /* the counted spots clear, the rings of the detection quieter */
    l->quiet = quiet;
    l->has_z = true;
    for (int i = 0; i < t.n; i++) {
        const i64 *row = t.v + (size_t)i * (size_t)t.cols;
        i32 label = t.cols == 6 ? (i32)row[5] : cells ? viewer_label_at(cells, 0, (int)row[1], (int)row[2]) : 1;
        Color c = label > 0 ? in_cell : outside;
        viewer_point(l, (double)row[0], (double)row[1], (double)row[2], 9, c, NULL, NULL);
    }
    mem_free(t.v);
}
/* "3 possibly missed bud, 1 uncertain bud": how often each flag occurs, the most frequent first */
static void flag_counts(Buf *b, const Csv *c) {
    int col = csv_col(c, "flag");
    struct { const char *flag; int n; } seen[32];
    int kinds = 0;
    for (int r = 0; col >= 0 && r < c->rows; r++) {
        int k = 0;
        while (k < kinds && !str_eq(seen[k].flag, c->cell[r][col])) k++;
        if (k == kinds) { if (kinds == COUNT(seen)) continue; seen[kinds].flag = c->cell[r][col]; seen[kinds++].n = 0; }
        seen[k].n++;
    }
    for (int done = 0; done < kinds; done++) {
        int best = -1;
        for (int k = 0; k < kinds; k++) if (seen[k].n > 0 && (best < 0 || seen[k].n > seen[best].n)) best = k;
        if (best < 0) break;
        const Mark *m = mark_of(seen[best].flag);
        buf_fmt(b, "%s%d %s", done ? ", " : "", seen[best].n, m ? m->name : seen[best].flag);
        seen[best].n = -1;
    }
    if (!kinds) buf_str(b, "none");
}
/* what is said of an image when it opens; f: 0 = bud_flags.csv, 1 = cell_flags.csv */
static void count_open(int f, const Csv *c, const Layer *buds, Buf *summary, Buf *high) {
    if (f == 0 && buds) { buf_str(summary, "bud model result loaded; cells to check: "); flag_counts(summary, c); }
    if (f == 1 && c->rows) { buf_str(high, "; high ASH1/CLB2: "); flag_counts(high, c); }
}

/* All layers of one image, grouped and ordered from the bottom up (read_smfish_json + _open of the plugin). */
static const char *colormap_in(const Json *c, const char *channel) {         /* "channels": {channel: {"colormap": ...}} somewhere in a config */
    if (!c || (c->type != J_DICT && c->type != J_LIST)) return NULL;
    if (c->type == J_DICT) {
        const char *own = json_text(json_get(json_get(json_get(c, "channels"), channel), "colormap"), NULL);
        if (own) return own;
    }
    for (int i = 0; i < c->n; i++) { const char *found = colormap_in(c->v[i], channel); if (found) return found; }
    return NULL;
}
static void load_image(void *ctx) {
    Load *L = ctx;
    Viewer *nv = L->nv = viewer_new();
    const char *folder = L->folder;
    char *json = in_folder(folder, "img.json");
    if (!file_exists(json)) fail("%s has no img.json: it is not an image folder of buddy, or step 1 (read) has not run for it yet.", folder);
    Json *img = json_load(json);
    const Json *results = json_get(img, "results");
    const Json *scale = json_get(json_get(img, "parameters"), "scale");
    if (scale && scale->type == J_LIST && scale->n >= 2) { nv->voxel_z = json_num(scale->v[0], 0); nv->voxel_xy = json_num(scale->v[1], 0); }
    /* the cell masks: the hand-corrected copy, else the aligned copy, else the segmentation */
    static const char *const cell_files[] = { "corrected/DIC_corrected_masks.tif", "aligned_DIC_masks.tif", "DIC_masks_pp.tif" };
    static const char *const dic_files[] = { "aligned_DIC.tif", "DIC.tif" };
    static const char *const dapi_files[] = { "corrected/DAPI_corrected_masks.tif", "DAPI_masks.tif" };
    char *path;
    /* images */
    prefer(folder, dic_files, 2, &path);
    add_image(L, path, "DIC", "gray", "images", NULL, true);
    path = in_folder(folder, "DAPI.tif");
    add_image(L, path, "DAPI", "blue", "images", NULL, true);
    /* a fluorescence channel has a "colormap" in its results entry (other keys, such as "alignment", are skipped) */
    StrList channels = {0};
    for (int i = 0; results && results->type == J_DICT && i < results->n; i++)
        if (results->v[i]->type == J_DICT && json_get(results->v[i], "colormap")) PUSH(channels, results->keys[i]);
    /* before step 3 there are no such entries yet: the channels that step 1 read, in the colours of the config file */
    const Json *was_read = json_get(json_get(json_get(results, "settings"), "read"), "channels");
    Json *config = NULL;
    if (!channels.n && was_read && was_read->type == J_DICT) {
        for (int i = 0; i < was_read->n; i++) if (!str_eq(was_read->keys[i], "DAPI")) PUSH(channels, was_read->keys[i]);
        Guard g;
        if (file_exists(L->cfg) && !dir_exists(L->cfg) && TRY(&g)) { config = json_load(L->cfg); guard_ok(&g); }
    }
    const char **wanted = NEW(const char *, channels.n + 1), **colour = NEW(const char *, channels.n + 1);
    for (int i = 0; i < channels.n; i++) {
        const char *of_config = colormap_in(config, channels.v[i]);
        wanted[i] = json_text(json_get(json_get(results, channels.v[i]), "colormap"), of_config ? of_config : "gray");
    }
    viewer_distinct_colormaps(wanted, channels.n, colour);
    for (int i = 0; i < channels.n; i++) {
        const char *ch = channels.v[i];
        path = str_fmt("%s/%s.tif", folder, ch);
        add_image(L, path, ch, colour[i], "raw", ch, false);
    }
    for (int i = 0; i < channels.n; i++) {
        const char *ch = channels.v[i];
        path = str_fmt("%s/%s_filtered.tif", folder, ch);
        char *name = str_fmt("%s background filtered", ch);
        add_image(L, path, name, colour[i], "filtered", ch, true);
    }
    /* the masks are read before the spots (spots are coloured by the cell they are in), but added after them */
    prefer(folder, cell_files, 3, &path);
    Arr cell_mask = {0};
    if (file_exists(path)) cell_mask = tiff_read(path);
    PType cell_type = cell_mask.type;
    if (cell_mask.p && cell_mask.d != 1) { Arr one = max_project(cell_mask); cell_mask = one; }
    if (cell_mask.p && cell_mask.type != I32) cell_mask = arr_to(cell_mask, I32);
    Layer probe = { .kind = LAYER_LABELS, .data = cell_mask };
    for (int i = 0; i < channels.n; i++) {
        const char *ch = channels.v[i];
        const Json *thr = json_get(json_get(results, ch), "threshold");
        Buf name = {0};
        if (json_get(json_get(results, ch), "glint")) buf_fmt(&name, "%s spots detected (Glint)", ch);
        else {
            buf_fmt(&name, "%s spots detected thr=", ch);
            if (thr) json_python(&name, thr); else buf_str(&name, "0");
        }
        path = str_fmt("%s/%s_spots.npy", folder, ch);
        int cm = viewer_colormap(colour[i]);
        /* with the counted spots as dots on the same places, the rings of the detection wait until one zooms in */
        char *dpath = str_fmt("%s/%s_decomposed_spots.npy", folder, ch);
        add_spots(L, path, name.v, ch, cell_mask.p ? &probe : NULL, SYM_DISC, viewer_marker_color(cm, true), viewer_marker_color(cm, false), file_exists(dpath));
        char *dname = str_fmt("%s decomposed spots", ch);
        add_spots(L, dpath, dname, ch, cell_mask.p ? &probe : NULL, SYM_DOT, viewer_marker_color(cm, true), viewer_marker_color(cm, false), false);
    }
    Layer *cells = NULL;
    if (cell_mask.p) { cells = add_labels(L, cell_mask, CELLS, COLORS_RANDOM, true, 0.08, BLEND_ADDITIVE); cells->file_type = cell_type; }
    prefer(folder, dapi_files, 2, &path);
    if (file_exists(path)) add_labels(L, tiff_read(path), "DAPI masks", COLORS_RANDOM, false, 0.2, BLEND_ADDITIVE);
    /* buds: the masks, and boxes around the cells the bud model was unsure about / the unbudded cells with high ASH1/CLB2 */
    char *bud_file = in_folder(folder, "corrected/bud_corrected_masks.tif");
    Layer *buds = NULL;
    if (file_exists(bud_file)) buds = add_labels(L, tiff_read(bud_file), BUDS, COLORS_BUDS, true, 0.34, BLEND_TRANSLUCENT);
    static const char *const flag_files[] = { "bud_flags.csv", "cell_flags.csv" };
    Layer *boxes = NULL;
    Buf summary = {0}, high = {0};
    bool bud_flags = false;
    for (int f = 0; f < 2; f++) {
        path = in_folder(folder, flag_files[f]);
        if (!file_exists(path)) continue;
        Csv c = csv_read(path);
        if (f == 0) bud_flags = true;
        int cf = csv_col(&c, "flag"), cr = csv_col(&c, "reason"), cl = csv_col(&c, "label");
        int y0 = csv_col(&c, "y0"), x0 = csv_col(&c, "x0"), y1 = csv_col(&c, "y1"), x1 = csv_col(&c, "x1");
        if (cf < 0 || y0 < 0 || x0 < 0 || y1 < 0 || x1 < 0) { count_open(f, &c, buds, &summary, &high); continue; }
        Csv open = { c.names, 0, NEW(char **, c.rows + 1) };         /* the rows that have not been dealt with yet */
        for (int r = 0; r < c.rows; r++) {
            if (!boxes) { boxes = viewer_add_points(nv, "check these buds", SYM_SQUARE); snprintf(boxes->group, sizeof boxes->group, "masks"); }
            double ya = csv_num(&c, r, y0, 0), xa = csv_num(&c, r, x0, 0), yb = csv_num(&c, r, y1, 0), xb = csv_num(&c, r, x1, 0);
            char *tip = mark_tip(c.cell[r][cf]);
            const Mark *m = mark_of(c.cell[r][cf]);
            viewer_point(boxes, 0, (ya + yb) / 2, (xa + xb) / 2, MAX(yb - ya, xb - xa) + 10, m ? m->color : 0xffffffff, tip, c.cell[r][cf]);
            VPoint *p = &boxes->points.v[boxes->points.n - 1];
            int one, two;                                    /* a pair: "cells 18 and 25: ..." */
            if (cl >= 0) p->cell = (i32)csv_num(&c, r, cl, 0);
            if (cr >= 0 && sscanf(c.cell[r][cr], "cells %d and %d:", &one, &two) == 2) { p->cell = one; p->other = two; }
            /* a bud that is in no mask: the mark is on the cell beside it, and a ring where the bud is */
            if (cr >= 0 && str_eq(c.cell[r][cf], "bud without nucleus") && sscanf(c.cell[r][cr], "beside cell %d:", &one) == 1) { p->cell = one; p->ring = true; }
            if (!cells_mark_done(nv, p)) open.cell[open.rows++] = c.cell[r];
        }
        count_open(f, &open, buds, &summary, &high);
    }
    if (!(buds && bud_flags)) {
        /* no bud model output: pre-mark small cells as buds and circle the cells that are not round */
        summary.n = 0;
        if (summary.v) summary.v[0] = 0;
        if (cells) {
            int h = cells->data.h, w = cells->data.w;
            Arr seed = arr_new(U8, 1, h, w);
            const u8 *earlier = buds && buds->data.h == h && buds->data.w == w ? buds->data.p : NULL;      /* keep buds annotated earlier */
            EngineBoxes small = {0}, odd = {0};
            engine_seed_buds(cells->data.p, h, w, earlier, seed.p, &small, &odd);
            PType was = buds ? buds->file_type : U8;
            if (buds) viewer_remove(nv, buds);
            buds = add_labels(L, seed, BUDS, COLORS_BUDS, true, 0.34, BLEND_TRANSLUCENT);
            buds->file_type = was;
            if (boxes) viewer_move_after(nv, boxes, buds);
            if (small.n) {
                Layer *l = viewer_add_shapes(nv, "potential buds");
                snprintf(l->group, sizeof l->group, "masks");
                for (int i = 0; i < small.n; i++) viewer_shape(l, SHAPE_BOX, small.v[i].y0, small.v[i].x0, small.v[i].y1, small.v[i].x1, mark_of("potential buds")->color, 0, 2);
            }
            if (odd.n) {
                Layer *l = viewer_add_shapes(nv, "potentially budded");
                snprintf(l->group, sizeof l->group, "masks");
                for (int i = 0; i < odd.n; i++) viewer_shape(l, SHAPE_ELLIPSE, odd.v[i].y0, odd.v[i].x0, odd.v[i].y1, odd.v[i].x1, mark_of("potentially budded")->color, 0, 2);
            }
            buf_fmt(&summary, "NO BUD MODEL OUTPUT (step 3 has not run for this image): %d small cell(s) pre-marked as bud by the old size rule (boxes, not a prediction), "
                    "%d non-round cell(s) circled", small.n, odd.n);
        } else buf_str(&summary, "No cell masks yet (step 2 has not run for this image): nothing to correct.");
    }
    if (high.v) buf_str(&summary, high.v);
    /* cell-cycle phases: S, G2 or M written on the cell */
    path = in_folder(folder, "cell_cycle.csv");
    if (cells && file_exists(path)) {
        Csv c = csv_read(path);
        int cid = csv_col(&c, "image_cell_id"), cp = csv_col(&c, "cell_cycle_phase"), cw = csv_col(&c, "why");
        Layer *l = NULL;
        if (cid >= 0 && cp >= 0) {
            int h = cells->data.h, w = cells->data.w;
            size_t n = (size_t)h * (size_t)w;
            const i32 *m = cells->data.p;
            i32 top = max_label(m, n);
            double *sy = NEW(double, (size_t)top + 1), *sx = NEW(double, (size_t)top + 1);
            int *sn = NEW(int, (size_t)top + 1);
            for (size_t i = 0; i < n; i++) if (m[i] > 0) { sy[m[i]] += (double)(i / (size_t)w); sx[m[i]] += (double)(i % (size_t)w); sn[m[i]]++; }
            for (int r = 0; r < c.rows; r++) {
                const char *phase = c.cell[r][cp];
                if (!str_eq(phase, "S") && !str_eq(phase, "G2") && !str_eq(phase, "M")) continue;
                int id = (int)csv_num(&c, r, cid, 0);
                if (id <= 0 || id > top || !sn[id]) continue;                     /* a cell that is not in the mask */
                if (!l) { l = viewer_add_points(nv, "cell cycle", SYM_TEXT); snprintf(l->group, sizeof l->group, "cellcycle"); }
                char *tip = str_fmt("%s: %s\ncell %d", phase, cw >= 0 ? c.cell[r][cw] : "", id);
                viewer_point(l, 0, sy[id] / sn[id] - 9, sx[id] / sn[id] + 7, 1, 0xffffffff, tip, phase);
                l->points.v[l->points.n - 1].cell = id;
            }
        }
    }
    snprintf(L->summary, sizeof L->summary, "%s", summary.v ? summary.v : "");
}

static void review_pick_folder(void);
/* The z-stacks of an image that was opened as projections: read in the background once they are wanted, one layer at a
   time and only the layers that are shown. Ticking and unticking meanwhile only changes what is wanted: nothing piles up. */
typedef struct { char file[2400], name[200]; long as; bool flat; Arr data; } StackJob;
static bool stack_job;
static void stack_work(void *ctx) {
    StackJob *j = ctx;
    j->flat = !file_exists(j->file) || tiff_info(j->file).planes <= 1;
    if (!j->flat) j->data = tiff_read(j->file);
}
static void stack_done(void *ctx, const char *error) {
    StackJob *j = ctx;
    Viewer *v = A.viewer;
    stack_job = false;
    Layer *l = v->emptied == j->as ? viewer_find(v, j->name) : NULL;
    if (error) {
        if (l) { if (l->needed) l->needed = -1; v->want_stacks = v->three = false; v->max_proj = true; app_error("The z-stack could not be read", error); }
    } else if (l && l->kind == LAYER_IMAGE && l->data.d <= 1 && !j->flat) viewer_stack_arrived(v, l, j->data);
    else {
        if (l) l->flat = true;
        arr_free(&j->data);
    }
    free(j);
    ui_refresh();
}
static void stacks_tick(void) {
    Viewer *v = A.viewer;
    if (!v->projections) return;
    R.max_project = !v->want_stacks;
    if (stack_job || pipeline_running() || R.loading) return;
    bool shown = v->want_stacks || v->three, needed = false;
    for (int i = 0; i < v->layers.n; i++) needed |= v->layers.v[i]->needed > 0 && viewer_stack_to_come(v, v->layers.v[i]);
    if (!shown && !needed) return;
    for (int i = v->layers.n - 1; i >= 0; i--) {
        Layer *l = v->layers.v[i];
        if (l->kind != LAYER_IMAGE || (needed ? l->needed <= 0 : !l->visible) || l->flat || l->data.d > 1) continue;
        bool filtered = str_eq(l->group, "filtered");
        const char *channel = str_eq(l->name, "DAPI") ? "DAPI" : l->channel;
        if (!*channel) { l->flat = true; continue; }        /* DIC: one plane */
        StackJob *j = calloc(1, sizeof *j);
        snprintf(j->file, sizeof j->file, "%s/%s%s.tif", R.folder, channel, filtered ? "_filtered" : "");
        snprintf(j->name, sizeof j->name, "%s", l->name);
        j->as = v->emptied;
        stack_job = true;
        char *what = str_fmt("Reading the z-stack of %s\xe2\x80\xa6", channel);
        app_job(what, stack_work, stack_done, j);
        mem_free(what);
        return;
    }
}

static bool has_group(const Viewer *v, const char *group) { for (int i = 0; i < v->layers.n; i++) if (str_eq(v->layers.v[i]->group, group)) return true; return false; }
static void loaded(void *ctx, const char *error) {
    Load *L = ctx;
    Viewer *v = A.viewer, *nv = L->nv;
    R.loading = false;
    bool check = R.check, late = L->result && (pipeline_running() || (v->layers.n && !review_shows_result()));      /* the next step runs already, or another image was opened */
    R.check = false;
    if (L->result && (error || late)) {
        if (!error) { viewer_clear(nv); mem_free(nv->layers.v); mem_free(nv); }
        else if (!pipeline_running()) set_status(true, "%s could not be opened: %.900s", L->stem, error);
        free(L);
        if (check && !pipeline_running()) review_open_experiment();
        return;
    }
    if (error) {
        set_status(true, "%s could not be opened: %.900s", L->stem, error);
        app_error("The image could not be opened", error);
        free(L);
        return;
    }
    /* layers that were there already keep the visibility the user chose; new ones follow the group check boxes */
    for (int i = 0; i < nv->layers.n; i++) {
        Layer *l = nv->layers.v[i], *old = viewer_find(v, l->name);
        if (old && old->kind == l->kind && str_eq(old->group, l->group)) { l->visible = old->visible; l->wanted = old->wanted; }
        else group_arrived(l);
        if (old && old->kind == LAYER_LABELS && l->kind == LAYER_LABELS) { l->contour = old->contour; l->brush = old->brush; l->opacity = old->opacity; }
    }
    if (L->result && !has_group(nv, "filtered"))            /* before step 3 the channels themselves are what there is to see */
        for (int i = 0; i < nv->layers.n; i++) if (str_eq(nv->layers.v[i]->group, "raw")) nv->layers.v[i]->visible = true;
    bool first = !v->layers.n;
    viewer_take(v, nv);
    R.showing = L->result; R.shown_as = v->emptied;
    if (L->result && first && live_place(&v->zoom, &v->ox, &v->oy, &v->fit_w, &v->fit_h)) {       /* exactly where the live view had it */
        v->fit = false;
        v->fit_zoom = v->zoom; v->fit_ox = v->ox; v->fit_oy = v->oy;
    }
    int pairs, orphans;
    update_links(v, &pairs, &orphans);
    Layer *buds = viewer_find(v, BUDS);
    if (buds) { buds->selected = BUD; viewer_select(v, buds); if (!L->result && !v->three) v->tool = TOOL_PAINT; }      /* no stray paint while the pipeline is in view */
    v->projections = true; v->max_proj = R.max_project; v->want_stacks = !R.max_project;       /* see stacks_tick */
    v->edits = 0;
    R.saved_edits = 0;
    R.current = L->index;
    snprintf(R.folder, sizeof R.folder, "%s", L->folder);
    snprintf(R.stem, sizeof R.stem, "%s", L->stem);
    if (R.images.n > 1 || L->index >= 0) snprintf(R.title, sizeof R.title, "image %d/%d: %s", L->index + 1, R.images.n, L->stem);
    else snprintf(R.title, sizeof R.title, "%s", L->stem);
    set_status(false, "%s", L->summary);
    snprintf(R.bud_status, sizeof R.bud_status, "%d bud(s) linked to a mother, %d without mother.", pairs, orphans);
    char *title = str_fmt("%s - buddy", L->stem);
    plat_title(title);
    mem_free(title);
    free(L);
    if (check) review_check();
}
static void start_load(const char *folder, const char *stem, int index, bool result) {
    if (R.loading || A.jobs > (stack_job ? 1 : 0)) { set_status(true, "The program is busy (%s) - try again when it is done.", A.status); return; }
    Load *L = calloc(1, sizeof *L);
    snprintf(L->folder, sizeof L->folder, "%s", folder);
    snprintf(L->stem, sizeof L->stem, "%s", stem);
    L->index = index; L->result = result;
    snprintf(L->cfg, sizeof L->cfg, "%s", A.cfg_file);
    R.loading = true;
    char *what = str_fmt("Opening %s\xe2\x80\xa6", stem);
    app_job(what, load_image, loaded, L);
    mem_free(what);
}
static void open_now(void *ctx) {
    int i = (int)(intptr_t)ctx;
    if (i < 0 || i >= R.images.n) return;
    EngineImage *im = &R.images.v[i];
    if (im->stage == STAGE_NONE) { set_status(true, "%s has not been processed yet: run steps 1-3 of the buddy pipeline first.", im->stem); return; }
    start_load(im->folder, im->stem, i, false);
}
static void open_index(int i) { app_leave_image(open_now, (void *)(intptr_t)i); }
/* Read the open image again, for example after the projection option changed */
static void reopen_now(void *ctx) {
    (void)ctx;
    if (R.folder[0]) start_load(R.folder, R.stem, R.current, false);
}

static void list_images(const char *select_folder) {
    Guard g;
    EngineImages list = {0};
    if (TRY(&g)) {
        list = engine_list_images(file_exists(A.cfg_file) && !dir_exists(A.cfg_file) ? A.cfg_file : NULL, A.inputdir, A.outputdir);
        guard_ok(&g);
    } else { set_status(true, "%.900s", g.message); return; }
    engine_images_free(&R.images);
    mem_free(R.saved);
    R.images = list;
    R.saved = NEW(bool, list.n + 1);
    R.current = -1;
    for (int i = 0; select_folder && i < list.n; i++) {
        char *a = path_full(list.v[i].folder), *b = path_full(select_folder);
        if (str_eq(a, b)) R.current = i;
        mem_free(a); mem_free(b);
    }
}
static void open_experiment_now(void *ctx) {
    (void)ctx;
    if (!A.outputdir[0] && !A.inputdir[0]) { set_status(true, "Choose a config file first (or the output folder)."); return; }
    list_images(NULL);
    if (!R.images.n) { set_status(true, "No images found in %s", A.inputdir[0] ? A.inputdir : A.outputdir); return; }
    int processed = 0, first = -1;
    for (int i = 0; i < R.images.n; i++) if (R.images.v[i].stage != STAGE_NONE) { processed++; if (first < 0) first = i; }
    set_status(false, "%d image(s), %d processed", R.images.n, processed);
    if (first >= 0) open_now((void *)(intptr_t)first);
    else set_status(true, "%d image(s) found, none processed yet: run steps 1-3 of the buddy pipeline first.", R.images.n);
}
void review_open_experiment(void) { start_once(); app_leave_image(open_experiment_now, NULL); }

static char pending_folder[2048];
static void open_folder_now(void *ctx) {
    (void)ctx;
    char *full = path_full(pending_folder), *parent = path_dir(full);
    char *json = path_join(full, "img.json");
    if (!file_exists(json) && dir_exists(full)) {
        /* not an image folder: perhaps an output folder with image folders in it */
        snprintf(A.outputdir, sizeof A.outputdir, "%s", full);
        A.inputdir[0] = 0;
        open_experiment_now(NULL);
    } else {
        snprintf(A.outputdir, sizeof A.outputdir, "%s", parent);
        list_images(full);
        int index = R.current;
        R.current = -1;
        start_load(full, path_name(full), index, false);
    }
    mem_free(full); mem_free(parent); mem_free(json);
}
void review_open_folder(const char *folder) {
    start_once();
    A.panel = 2;
    snprintf(pending_folder, sizeof pending_folder, "%s", folder);
    app_leave_image(open_folder_now, NULL);
}

/* ================================================================================== saving */
bool review_unsaved(void) { return R.folder[0] && A.viewer->layers.n && A.viewer->edits != R.saved_edits; }

static void write_mask(const char *folder, const char *name, const Layer *l) {
    char *path = path_join(folder, name);
    Arr a = l->data;
    if (a.type != l->file_type) {
        Arr c = arr_to(a, l->file_type);
        tiff_write(path, c, NULL);
        arr_free(&c);
    } else tiff_write(path, a, NULL);
    mem_free(path);
}
/* _review._save: links newly painted buds to their mothers, redraws the links and saves the corrected masks */
static bool save_now(void) {
    Viewer *v = A.viewer;
    Layer *cl = viewer_find(v, CELLS), *bl = viewer_find(v, BUDS), *dl = viewer_find(v, "DAPI masks");
    if (!R.folder[0] || !cells_of(cl) || !buds_of(bl)) { set_status(true, "Nothing to save: open an image with cell masks first."); return false; }
    double tic = now();
    char *applied = NULL;
    if (v->lines && v->lines->shapes.n) {                       /* lines drawn but not applied */
        char *text = apply_drawn_lines(v);
        char *dot = strstr(text, ". ");
        if (dot) *dot = 0;
        applied = str_fmt(" - drawn lines applied: %s", text);
        mem_free(text);
    }
    int h = cl->data.h, w = cl->data.w, pairs = 0, orphans = 0;
    volatile int newly = 0;
    size_t n = (size_t)h * (size_t)w;
    Guard g;
    i32 *volatile merged = NULL;
    volatile bool ok = false;
    if (TRY(&g)) {
        merged = NEW_RAW(i32, n);
        memcpy(merged, cl->data.p, sizeof(i32) * n);
        newly = engine_link_buds(merged, bl->data.p, h, w);
        guard_ok(&g);
        ok = true;
    } else app_error("The corrections could not be saved", g.message);
    if (!ok) { mem_free(applied); return false; }
    viewer_replace(v, cl, merged);
    mem_free(merged);
    update_links(v, &pairs, &orphans);
    ok = false;
    if (TRY(&g)) {
        char *corrected = path_join(R.folder, "corrected");
        make_dirs(corrected);
        write_mask(corrected, "DIC_corrected_masks.tif", cl);
        write_mask(corrected, "bud_corrected_masks.tif", bl);
        if (dl) write_mask(corrected, "DAPI_corrected_masks.tif", dl);
        mem_free(corrected);
        guard_ok(&g);
        ok = true;
    } else { set_status(true, "Not saved: %.900s", g.message); app_error("The corrected masks could not be saved", g.message); }
    if (!ok) { mem_free(applied); return false; }
    R.saved_edits = v->edits;
    if (R.current >= 0 && R.current < R.images.n) { R.saved[R.current] = true; R.images.v[R.current].corrected = true; }
    set_status(false, "%s saved in %.1f\xc2\xa0s: %d bud(s) linked to a mother (%d new), %d without mother%s%s",
               R.stem, now() - tic, pairs, (int)newly, orphans, orphans ? " - see the white circles" : "", applied ? applied : "");
    snprintf(R.bud_status, sizeof R.bud_status, "%d bud(s) linked to a mother, %d without mother.", pairs, orphans);
    log_line("%s", R.status);
    app_toast(false, "Corrected masks of %s saved", R.stem);
    mem_free(applied);
    return true;
}
void review_save(void (*then)(void *ctx), void *ctx) { if (save_now() && then) then(ctx); }

/* ================================================================================== the panel */
static void new_line_layer(void) {
    Viewer *v = A.viewer;
    if (!v->layers.n) return;
    if (!v->lines) {
        Layer *l = viewer_add_shapes(v, DRAWN);
        snprintf(l->group, sizeof l->group, "masks");
        v->lines = l;
    }
    v->lines->visible = true;
    v->tool = TOOL_LINE;
    snprintf(R.bud_status, sizeof R.bud_status, "Draw a line from each bud to its mother, then Apply.");
}
static void apply_links(void) {
    if (!A.viewer->layers.n) return;
    char *text = apply_drawn_lines(A.viewer);
    snprintf(R.bud_status, sizeof R.bud_status, "%s", text);
    mem_free(text);
    if (A.viewer->tool == TOOL_LINE) A.viewer->tool = TOOL_PAN;
}
void review_keys(void) {
    start_once();
    if (ui_key('S', MOD_CTRL) && !R.loading) save_now();
    if (ui_key('L', 0)) new_line_layer();
}

/* the image that is open, previous / save / next, and what happened: at the bottom of every tab, always in the same place */
static void image_bar(Rect *col) {
    Viewer *v = A.viewer;
    bool busy = R.loading || pipeline_running();
    int status_h = R.status[0] ? draw_text_wrap(rect(0, 0, col->w, 0), R.status, FONT_NORMAL, 0, false) : 0;
    status_h = CLAMP(status_h, 2 * draw_text_wrap(rect(0, 0, col->w, 0), "x", FONT_NORMAL, 0, false), S(130));      /* room for two lines: the buttons stay where they are */
    Rect status = cut_bottom(col, status_h);
    cut_bottom(col, GAP);
    Rect buttons = cut_bottom(col, ROW);
    cut_bottom(col, GAP);
    Rect title = cut_bottom(col, S(22));
    cut_bottom(col, S(6));
    Rect dot = cut_right(&title, review_unsaved() ? text_width("not saved", FONT_SMALL) + S(4) : 0);
    if (dot.w) draw_text_in(dot, "not saved", FONT_SMALL, T.warn, ALIGN_RIGHT);
    draw_text_in(title, R.title[0] ? R.title : "no image open", FONT_NORMAL | FONT_BOLD, R.title[0] ? T.text : T.text_off, ALIGN_LEFT);
    bool open = v->layers.n > 0 && R.folder[0];
    int n = R.images.n, i = R.current, g = S(4);
    int bw = (buttons.w - 3 * g) / 4;
    Rect b = cut_left(&buttons, bw);
    if (ui_button(b, "\xe2\x97\x80 previous", busy || i <= 0 ? UI_DISABLED : 0)) open_index(i - 1);
    ui_tooltip(b, "Open the previous image (asks first when this one has unsaved corrections)");
    cut_left(&buttons, g);
    b = cut_left(&buttons, bw - S(22));
    if (ui_button(b, "save", busy || !open ? UI_DISABLED : 0)) save_now();
    ui_tooltip(b, "Link newly painted buds to their mothers and save the corrected masks (Ctrl+S)");
    cut_left(&buttons, g);
    b = cut_left(&buttons, bw + S(30));
    if (ui_button(b, "save + next \xe2\x96\xb6", busy || !open ? UI_DISABLED : UI_PRIMARY)) {
        if (save_now()) {
            if (i >= 0 && i < n - 1) open_now((void *)(intptr_t)(i + 1));
            else { size_t len = strlen(R.status); snprintf(R.status + len, sizeof R.status - len, " - that was the last image"); }
        }
    }
    cut_left(&buttons, g);
    if (ui_button(buttons, "skip \xe2\x96\xb6", busy || i < 0 || i >= n - 1 ? UI_DISABLED : 0)) open_index(i + 1);
    ui_tooltip(buttons, "Open the next image without saving");
    clip_push(status);
    draw_text_wrap(status, R.status, FONT_NORMAL, R.status_bad ? T.error : T.text_dim, true);
    clip_pop();
    if (status_h >= S(130)) ui_tooltip(status, R.status);
}

static void images_tab(Rect r) {
    Viewer *v = A.viewer;
    bool busy = R.loading || pipeline_running();
    Rect col = r;
    if (app_path_row(&col, "config file", A.cfg_file, sizeof A.cfg_file, PICK_OPEN, ".json", "Choose a config file")) {
        app_set_config(A.cfg_file);
        if (file_exists(A.cfg_file) && !dir_exists(A.cfg_file)) set_status(false, "%s loaded - check the folders, then Open images", path_name(A.cfg_file));
    }
    app_path_row(&col, "input folder", A.inputdir, sizeof A.inputdir, PICK_FOLDER, NULL, "Choose the folder with the microscope images");
    app_path_row(&col, "output folder", A.outputdir, sizeof A.outputdir, PICK_FOLDER, NULL, "Choose the folder with the results");
    Rect row = cut_top(&col, ROW);
    if (ui_button(cut_left(&row, S(120)), "Open images", (busy ? UI_DISABLED : 0) | UI_PRIMARY)) review_open_experiment();
    cut_left(&row, GAP);
    Rect one = cut_left(&row, S(160));
    if (ui_button(one, "Open one folder\xe2\x80\xa6", busy ? UI_DISABLED : 0)) review_pick_folder();
    ui_tooltip(one, "Open one image folder (the folder with img.json) without a config file (Ctrl+O)");
    cut_top(&col, S(4));
    row = cut_top(&col, ROW);
    if (ui_check(row, "show stacks as maximum projections (fast)", &R.max_project, 0) && v->projections) {
        v->max_proj = R.max_project; v->want_stacks = !R.max_project;
        viewer_changed(v);
    }
    ui_tooltip(row, "Off: the whole z-stacks are read in the background (more memory); the z slider under the image then works.\nThe same as the box \"max projection\" under the image.");
    cut_top(&col, S(4));
    draw_round(col, S(4), T.field);
    Rect list = ui_scroll_begin("image list", rect_inset(col, S(3)));
    Rect clip = clip_now();
    if (!R.images.n) draw_text_in(cut_top(&list, S(30)), "  The images of the experiment are listed here.", FONT_NORMAL, T.text_off, ALIGN_LEFT);
    for (int i = 0; i < R.images.n; i++) {
        EngineImage *im = &R.images.v[i];
        Rect item = cut_top(&list, S(24));
        if (item.y + item.h < clip.y || item.y > clip.y + clip.h) continue;
        ui_push_id("image", i);
        if (ui_selectable(item, "row", i == R.current) && !busy && i != R.current) open_index(i);
        ui_pop_id();
        static const char *const stage[] = { "not processed", "read", "segmented", "spots done" };
        const char *state = R.saved[i] ? "saved \xe2\x9c\x93" : im->stage == STAGE_SPOTS && im->bud_model ? "bud model" : stage[im->stage];
        Rect num = cut_left(&item, S(30));
        char t[16];
        snprintf(t, sizeof t, "%d", i + 1);
        draw_text_in(rect(num.x, num.y, num.w - S(6), num.h), t, FONT_SMALL, T.text_off, ALIGN_RIGHT);
        Rect st = cut_right(&item, S(92));
        draw_text_in(rect(st.x, st.y, st.w - S(6), st.h), state, FONT_SMALL, R.saved[i] ? T.ok : im->stage == STAGE_NONE ? T.text_off : T.text_dim, ALIGN_RIGHT);
        draw_text_in(item, im->stem, FONT_NORMAL, im->stage == STAGE_NONE ? T.text_off : T.text, ALIGN_LEFT);
        if (text_width(im->stem, FONT_NORMAL) > item.w) ui_tooltip(item, im->stem);
    }
    ui_scroll_end(list);
}

static void buds_tab(Rect r) {
    Viewer *v = A.viewer;
    bool open = v->layers.n > 0;
    Rect col = ui_scroll_begin("buds tab", r);
    Layer *buds = viewer_find(v, BUDS);
    ui_heading(&col, "Paint");
    Rect row = cut_top(&col, ROW);
    int bw = (row.w - 2 * S(4)) / 3;
    bool can = buds && buds->editable;
    bool painting = can && v->selected == buds && v->tool == TOOL_PAINT;
    if (ui_button(cut_left(&row, bw), "bud (1)", (can ? 0 : UI_DISABLED) | (painting && buds->selected == BUD ? UI_ON : 0))) { viewer_select(v, buds); buds->visible = true; buds->selected = BUD; v->tool = TOOL_PAINT; viewer_changed(v); }
    cut_left(&row, S(4));
    if (ui_button(cut_left(&row, bw), "mother (3)", (can ? 0 : UI_DISABLED) | (painting && buds->selected == BUD_MOTHER ? UI_ON : 0))) { viewer_select(v, buds); buds->visible = true; buds->selected = BUD_MOTHER; v->tool = TOOL_PAINT; viewer_changed(v); }
    cut_left(&row, S(4));
    if (ui_button(row, "eraser", (can ? 0 : UI_DISABLED) | (can && v->selected == buds && v->tool == TOOL_ERASE ? UI_ON : 0))) { viewer_select(v, buds); buds->visible = true; v->tool = TOOL_ERASE; viewer_changed(v); }
    cut_top(&col, GAP);
    if (can) {
        row = cut_top(&col, ROW);
        ui_label(cut_left(&row, S(74)), "brush", T.text_dim);
        double b = buds->brush;
        if (ui_number(cut_right(&row, S(86)), "bud brush", &b, 1, 200, 1, 0, 0)) buds->brush = (int)b;
        cut_right(&row, S(4));
        b = buds->brush;
        if (ui_slider(row, "bud brush slider", &b, 1, 60, 0)) buds->brush = MAX((int)(b + 0.5), 1);
        cut_top(&col, GAP);
    }
    app_note(&col, "Paint in the 'bud masks' layer: 1 = bud (red), 3 = mother. Keys: 2 paint, 1 erase, [ ] brush size, Ctrl+Z undo. "
             "The right mouse button moves the image while a brush is chosen.", false);
    ui_heading(&col, "Link buds to mothers");
    row = cut_top(&col, ROW);
    if (ui_button(row, "New line layer (draw bud \xe2\x86\x94 mother)", (open ? 0 : UI_DISABLED) | (v->tool == TOOL_LINE ? UI_ON : 0))) new_line_layer();
    ui_tooltip(row, "Draw lines in the image by dragging (key L). Ctrl+Z removes the last line.");
    cut_top(&col, GAP);
    row = cut_top(&col, ROW);
    char label[64];
    snprintf(label, sizeof label, v->lines && v->lines->shapes.n ? "Apply links (%d line(s))" : "Apply links", v->lines ? v->lines->shapes.n : 0);
    if (ui_button(row, label, open ? UI_PRIMARY : UI_DISABLED)) apply_links();
    ui_tooltip(row, "Without drawn lines this only redraws the bud \xe2\x86\x92 mother links (e.g. after painting)");
    cut_top(&col, GAP);
    app_note(&col, R.bud_status[0] ? R.bud_status : "Draw a line linking each bud to its mother, then Apply.", false);
    ui_separator(&col);
    app_note(&col, "Draw a short line between a bud and its mother (either direction):", false);
    app_note(&col, "\xe2\x80\xa2 Bud missing from the segmentation: first paint it (label 1), then draw the line from the painted bud to its mother. "
             "A cell lying mostly under the paint is merged into the mother; painted pixels outside any cell are added to her.", false);
    app_note(&col, "\xe2\x80\xa2 Bud segmented as its own cell: that cell is merged into the mother (painted or not; the smaller of the two is the bud).", false);
    app_note(&col, "\xe2\x80\xa2 Bud linked to the wrong mother: draw the line from the bud (its red pixels) to the right mother. Nothing needs repainting.", false);
    app_note(&col, "Red line + dot: mother \xe2\x86\x92 bud. White circle: a bud without a mother. Saving also applies lines that were not applied yet.", false);
    ui_scroll_end(col);
}

/* ---- Cells: all cells of the image; a click brings the view to the cell ---- */
static i32 cells_scrolled;                                    /* the chosen cell the list has shown already */
static void cells_tab(Rect r) {
    Viewer *v = A.viewer;
    const Cells *cs = cells_of_view(v);
    Rect col = r;
    if (!cs || !cs->n) { app_note(&col, "The cells of the open image are listed here.", false); return; }
    static bool flagged_only;
    char t[160];
    int budded = 0;
    for (int i = 0; i < cs->n; i++) budded += cs->v[i].bud_area > 0;
    snprintf(t, sizeof t, "%d cells, %d with a bud, %d to check", cs->n, budded, cs->flagged);
    draw_text_in(cut_top(&col, S(22)), t, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
    Rect row = cut_top(&col, ROW);
    ui_check(row, "only the cells to check", &flagged_only, cs->flagged ? 0 : UI_DISABLED);
    ui_tooltip(row, "The cells the bud model was unsure about, and cells without a bud that have many ASH1/CLB2 spots");
    bool only = flagged_only && cs->flagged;
    cut_top(&col, S(4));
    Rect foot = cut_bottom(&col, S(40));
    ui_wrap(&foot, "Click a cell: the view glides to it. With the move tool a click on a cell in the image chooses it here.", T.text_dim);
    /* columns: number, phase, spots per channel, why to check */
    Rect head = cut_top(&col, S(22));
    int nch = cs->channels, cw = nch ? MIN(S(68), (col.w - S(180)) / nch) : 0, numw = S(50), phw = S(38);
    Rect h = rect_inset(head, S(3));
    draw_text_in(cut_left(&h, numw), "cell", FONT_SMALL, T.text_off, ALIGN_LEFT);
    draw_text_in(cut_left(&h, phw), "phase", FONT_SMALL, T.text_off, ALIGN_LEFT);
    for (int k = 0; k < nch; k++) {
        Rect c = cut_left(&h, cw);
        draw_text_in(rect(c.x, c.y, c.w - S(6), c.h), cs->channel[k].name, FONT_SMALL, color_mix(cs->channel[k].color, T.text, 0.35), ALIGN_RIGHT);
        ui_tooltip(c, "Detected spots on the cell (\"spots\" in the csv file of the channel)");
    }
    draw_round(col, S(4), T.field);
    Rect area = rect_inset(col, S(3));
    i32 chosen = cells_chosen();
    int rh = S(23), at = -1, rows = 0;
    for (int i = 0; i < cs->n; i++) { if (only && !cs->v[i].flag) continue; if (cs->v[i].label == chosen) at = rows; rows++; }
    if (chosen != cells_scrolled) { cells_scrolled = chosen; if (at >= 0) ui_scroll_show("cell list", area.h, at * rh, rh); }
    Rect list = ui_scroll_begin("cell list", area), clip = clip_now();
    for (int i = 0; i < cs->n; i++) {
        const Cell *c = &cs->v[i];
        if (only && !c->flag) continue;
        Rect item = cut_top(&list, rh);
        if (item.y + item.h < clip.y || item.y > clip.y + clip.h) continue;
        ui_push_id("cell", c->label);
        if (ui_selectable(item, "row", c->label == chosen)) {
            cells_scrolled = c->label == chosen ? 0 : c->label;
            cells_choose(v, cells_scrolled, true);              /* the chosen one again: no cell is chosen */
        }
        ui_pop_id();
        if (ui_hovered(item)) cells_hover(c->label);
        cut_left(&item, S(4));
        snprintf(t, sizeof t, "%d", c->label);
        draw_text_in(cut_left(&item, numw - S(4)), t, FONT_NORMAL, T.text, ALIGN_LEFT);
        Rect ph = cut_left(&item, phw);
        if (c->phase) draw_text_in(ph, c->phase, FONT_NORMAL | FONT_BOLD, viewer_phase_color(c->phase), ALIGN_LEFT);
        else draw_text_in(ph, c->bud_area ? "bud" : "", FONT_NORMAL, T.text_dim, ALIGN_LEFT);
        for (int k = 0; k < nch; k++) {
            Rect n = cut_left(&item, cw);
            snprintf(t, sizeof t, "%d", c->spots[k]);
            draw_text_in(rect(n.x, n.y, n.w - S(6), n.h), t, FONT_NORMAL, c->spots[k] ? T.text : T.text_off, ALIGN_RIGHT);
        }
        if (c->flag) {
            cut_left(&item, S(6));
            draw_disc(item.x + S(4), item.y + item.h / 2.0, 3 * ui_scale, c->flag_color);
            snprintf(t, sizeof t, "%s", c->flag);
            draw_text_in(rect(item.x + S(12), item.y, item.w - S(12), item.h), t, FONT_SMALL, T.text_dim, ALIGN_LEFT);
            ui_tooltip(item, c->flag);
        }
    }
    ui_scroll_end(list);
}

static void folder_picked(const char *path, void *ctx) { (void)ctx; review_open_folder(path); }
static void review_pick_folder(void) { dialog_pick(PICK_FOLDER, "Open an image folder (with img.json)", R.folder[0] ? R.folder : A.outputdir, NULL, folder_picked, NULL); }

/* The pipeline wrote new results: the open image is read again the next time this panel shows, unless it has unsaved
   corrections (those are never thrown away without asking) */
static bool results_stale, list_stale;
void review_results_changed(void) { results_stale = list_stale = true; }

/* ---- after a step: the image it worked on opens by itself, with its layers, where the live view showed it ---- */
void review_show_result(const char *stem) { R.want = true; snprintf(R.want_stem, sizeof R.want_stem, "%s", stem); ui_refresh(); }
bool review_shows_result(void) { return R.showing && A.viewer->emptied == R.shown_as; }
void review_tick(void) {
    stacks_tick();
    if (!R.want) return;
    if (pipeline_running()) { R.want = false; return; }
    if (A.jobs || R.loading || dialog_open()) return;
    R.want = false;
    if (A.viewer->layers.n || (A.panel == 2 && R.folder[0])) return;      /* the user opened something; this panel reads its own image again */
    start_once();
    list_images(NULL);
    int k = -1;
    for (int i = 0; i < R.images.n; i++) {
        if (R.images.v[i].stage == STAGE_NONE) continue;
        k = i;
        if (str_eq(path_name(R.images.v[i].folder), R.want_stem)) break;
    }
    if (k < 0) return;
    results_stale = R.browsed = false;
    start_load(R.images.v[k].folder, R.images.v[k].stem, k, true);
}
static void browse_now(void *ctx) {
    int i = (int)(intptr_t)ctx;
    if (R.loading || A.jobs > (stack_job ? 1 : 0) || i < 0 || i >= R.images.n) return;
    R.browsed = true;
    start_load(R.images.v[i].folder, R.images.v[i].stem, i, true);
}
static int find_image(const char *name) {
    for (int i = 0; i < R.images.n; i++) if (R.images.v[i].stage != STAGE_NONE && str_eq(path_name(R.images.v[i].folder), name)) return i;
    return -1;
}
const char *review_result_name(void) { return review_shows_result() && R.current >= 0 && R.current < R.images.n ? path_name(R.images.v[R.current].folder) : NULL; }
int review_stage_of(const char *name) {
    if (list_stale) { list_stale = false; start_once(); list_images(R.folder[0] ? R.folder : NULL); }
    int i = find_image(name);
    return i < 0 ? 0 : (int)R.images.v[i].stage;
}
void review_go(const char *name) {
    int i = find_image(name);
    if (i >= 0 && !R.loading && A.jobs <= (stack_job ? 1 : 0)) app_leave_image(browse_now, (void *)(intptr_t)i);
}
/* "image 3/12: name" and the arrows, at the right end of the line under the picture; an image is read when it is shown */
void review_result_browse(Rect *line) {
    int before = -1, after = -1, n = 0, at = 0;
    if (!review_shows_result()) return;
    for (int i = 0; i < R.images.n; i++) {
        if (R.images.v[i].stage == STAGE_NONE) continue;
        n++;
        if (i < R.current) before = i;
        else if (i == R.current) at = n;
        else if (after < 0) after = i;
    }
    if (n < 2) return;
    bool busy = R.loading || A.jobs > (stack_job ? 1 : 0);
    Rect b = cut_right(line, S(28));
    if (ui_button(b, "\xe2\x96\xb6", busy || after < 0 ? UI_DISABLED : 0)) app_leave_image(browse_now, (void *)(intptr_t)after);
    ui_tooltip(b, "Show the next image of this run");
    cut_right(line, S(4));
    b = cut_right(line, S(28));
    if (ui_button(b, "\xe2\x97\x80", busy || before < 0 ? UI_DISABLED : 0)) app_leave_image(browse_now, (void *)(intptr_t)before);
    ui_tooltip(b, "Show the previous image of this run");
    cut_right(line, S(8));
    char t[400];
    snprintf(t, sizeof t, "image %d/%d: %s", at, n, R.stem);
    int w = MIN(text_width(t, FONT_NORMAL | FONT_BOLD) + S(2), line->w / 2);
    draw_text_in(cut_right(line, w), t, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_RIGHT);
    cut_right(line, S(12));
}
const char *review_open_folder_name(void) { return R.folder; }
const char *review_open_name(void) { return R.current >= 0 || R.showing || R.folder[0] ? R.stem : ""; }
void review_open_image(const char *folder) {
    start_once();
    if (R.loading) return;
    for (int pass = 0; pass < 2; pass++) {
        if (pass || !R.images.n) list_images(R.folder[0] ? R.folder : NULL);
        for (int i = 0; i < R.images.n; i++) {
            char *a = path_full(R.images.v[i].folder), *b = path_full(folder);
            bool same = str_eq(a, b) && R.images.v[i].stage != STAGE_NONE;
            mem_free(a); mem_free(b);
            if (same) { app_leave_image(review_shows_result() || !A.viewer->layers.n ? browse_now : open_now, (void *)(intptr_t)i); return; }
        }
    }
    review_open_folder(folder);                                 /* of another experiment */
}
/* step 4 starts at the first image, or at the one the user went to; when that one is in view it is not read again */
void review_check(void) {
    if (R.loading) { R.check = true; return; }
    R.want = false;
    int first = 0;
    while (first < R.images.n && R.images.v[first].stage == STAGE_NONE) first++;
    bool this_one = review_shows_result() && (R.browsed || first == R.current);
    if (this_one) {
        R.showing = false;
        if (viewer_find(A.viewer, BUDS)) A.viewer->tool = TOOL_PAINT;
        return;
    }
    review_open_experiment();
}
void review_panel(Rect r) {
    start_once();
    if (results_stale && !R.loading && !A.jobs) {
        results_stale = false;
        if (R.folder[0]) {                                      /* also when the run closed the picture to free its memory */
            if (review_unsaved()) set_status(true, "The pipeline wrote new results for this image; it is not read again because of your unsaved corrections.");
            else reopen_now(NULL);
        }
    }
    static const char *const tabs[] = { "Images", "Buds", "Cells" };
    viewer_undone = undone;
    if (A.sub[2] > 2) A.sub[2] = 0;
    viewer_channel_shown = list_channel_shown; viewer_channel_show = list_channel_show;
    viewer_group_shown = list_group_shown; viewer_group_show = list_group_show;
    ui_tabs(cut_top(&r, S(28)), tabs, 3, &A.sub[2]);
    cut_top(&r, S(8));
    image_bar(&r);
    Rect p = app_page_begin("review page", A.sub[2], r);
    if (A.sub[2] == 0) images_tab(p); else if (A.sub[2] == 1) buds_tab(p); else cells_tab(p);
    app_page_end(r);
}
