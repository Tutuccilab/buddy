/* viewer.c - see viewer.h.
   The picture is made in two steps. First all image and label layers are combined into one picture of the size of the
   image ("comp"); that is only done again for the part that changed (a brush stroke changes a few pixels, moving a
   contrast slider everything). Then, every frame, the part of comp that is in view is copied to the window at the
   current zoom, and the points, lines and texts are drawn over it. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "viewer.h"
#include "marks.h"
#include "cells.h"
#include "json.h"
#include "view3d.h"
#include "figure.h"

const char *const viewer_colormaps[] = { "gray", "red", "green", "blue", "magenta", "cyan", "yellow", "gold", "lime", "orange" };
const int viewer_colormap_count = COUNT(viewer_colormaps);
static const Color cmap_colors[] = { 0xffffffff, 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffff00ff, 0xff00ffff, 0xffffff00, 0xffffd700, 0xff00ff00, 0xffffa500 };

struct Change { int kind; Layer *layer; int group, n; int *idx; i32 *old, *neu; VShape shape, before; };
#define FLASH_EDIT 0xffffd873                                /* the glow of what a correction, an undo or a redo changed */
enum { CHANGE_PIXELS, CHANGE_LINE, CHANGE_LINE_MOVE };     /* CHANGE_LINE_MOVE: shape n of the layer went from before to shape */

int viewer_colormap(const char *name) {
    if (name && str_eqi(name, "grey")) return 0;
    for (int i = 0; i < viewer_colormap_count; i++) if (name && str_eqi(name, viewer_colormaps[i])) return i;
    return 0;
}
/* Channels that ask for the same colour would look alike: the first keeps its colour, each later one gets the next
   colour of this list that no channel uses. Only what is shown changes, never the config. */
void viewer_distinct_colormaps(const char *const *wanted, int n, const char **out) {
    static const char *const spare[] = { "magenta", "gold", "lime", "cyan", "orange", "red", "green", "yellow" };
    for (int i = 0; i < n; i++) {
        out[i] = viewer_colormaps[viewer_colormap(wanted[i])];
        bool taken = false;
        for (int k = 0; k < i; k++) taken |= str_eq(out[k], out[i]);
        for (int s = 0; taken && s < COUNT(spare); s++) {
            bool used = false;
            for (int k = 0; k < i; k++) used |= str_eq(out[k], spare[s]);
            if (!used) { out[i] = spare[s]; taken = false; }
        }
    }
}
Color viewer_colormap_color(int cmap) { return cmap_colors[CLAMP(cmap, 0, viewer_colormap_count - 1)]; }
Color viewer_marker_color(int cmap, bool in_cell) {
    Color c = viewer_colormap_color(cmap);
    int ch[3] = { (int)(c >> 16 & 255), (int)(c >> 8 & 255), (int)(c & 255) };
    for (int i = 0; i < 3; i++) ch[i] = in_cell ? ch[i] + (255 - ch[i]) * 2 / 5 : ch[i] * 11 / 20 + 20;
    return 0xff000000u | (Color)ch[0] << 16 | (Color)ch[1] << 8 | (Color)ch[2];
}

static Color hsv(double h, double s, double v) {
    h = (h - floor(h)) * 6;
    int i = (int)h;
    double f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    double r = i == 0 ? v : i == 1 ? q : i == 2 ? p : i == 3 ? p : i == 4 ? t : v;
    double g = i == 0 ? t : i == 1 ? v : i == 2 ? v : i == 3 ? q : i == 4 ? p : p;
    double b = i == 0 ? p : i == 1 ? p : i == 2 ? t : i == 3 ? v : i == 4 ? v : q;
    return 0xff000000 | (u32)(r * 255 + 0.5) << 16 | (u32)(g * 255 + 0.5) << 8 | (u32)(b * 255 + 0.5);
}
static Color label_table[4096];
Color viewer_label_color(i32 label) {
    if (!label_table[1]) for (int i = 0; i < 4096; i++) {
        double h = i * 0.6180339887498949, s = 0.55 + 0.45 * fmod(i * 0.3819660112501051 * 3, 1.0);
        label_table[i] = hsv(h, s, 1.0);
    }
    return label ? label_table[(u32)label & 4095] : 0;
}

Viewer *viewer_new(void) {
    Viewer *v = NEW(Viewer, 1);
    v->zoom = 1; v->fit = true; v->max_proj = false; v->comp_all = true;
    return v;
}
static void changes_free(Change *c, int n) { for (int i = 0; i < n; i++) { mem_free(c[i].idx); mem_free(c[i].old); mem_free(c[i].neu); } }
void viewer_forget_undo(Viewer *v) {
    changes_free(v->undo.v, v->undo.n); changes_free(v->redo.v, v->redo.n);
    v->undo.n = v->redo.n = 0;
}
static void layer_free(Layer *l) {
    mem_free(l->name);
    arr_free(&l->data); arr_free(&l->proj);
    mem_free(l->lut);
    viewer_points_clear(l);
    mem_free(l->points.v); mem_free(l->shapes.v);
    mem_free(l);
}
static void extent(Viewer *v) {
    v->w = v->h = 0; v->nz = 1;
    for (int i = 0; i < v->layers.n; i++) {
        Layer *l = v->layers.v[i];
        if (!l->data.p) continue;
        v->w = MAX(v->w, l->data.w); v->h = MAX(v->h, l->data.h); v->nz = MAX(v->nz, l->data.d);
    }
    v->z = CLAMP(v->z, 0, v->nz - 1);
}
void viewer_clear(Viewer *v) {
    viewer_forget_undo(v);
    for (int i = 0; i < v->layers.n; i++) layer_free(v->layers.v[i]);
    v->layers.n = 0; v->selected = NULL; v->lines = NULL;
    v->stroke = v->lining = v->panning = false; v->grab = -1;
    v->edits = 0; v->fit = true; v->tool = TOOL_PAN; v->go_since = 0; v->emptied++;
    v->area_on = v->area_wanted = v->area_drag = v->area_new = v->pick_drag = false;
    v->projections = v->want_stacks = false;
    cells_forget();
    mem_free(v->touched); v->touched = NULL;
    extent(v);
    viewer_changed(v);
}
void viewer_changed(Viewer *v) { v->comp_all = true; v->looks++; }
void viewer_take(Viewer *v, Viewer *from) {
    int w = v->w, h = v->h;
    double zoom = v->zoom, ox = v->ox, oy = v->oy;
    bool had = v->layers.n > 0;
    viewer_clear(v);
    mem_free(v->layers.v);
    v->layers = from->layers;
    v->selected = from->selected; v->lines = from->lines;
    v->voxel_z = from->voxel_z; v->voxel_xy = from->voxel_xy;
    mem_free(from);
    /* another image: its points pop up now, but the rows of the list do not light up (all of them are new) */
    for (int i = 0; i < v->layers.n; i++) { v->layers.v[i]->born = now(); v->layers.v[i]->lit = 0; }
    extent(v);
    if (had && v->w == w && v->h == h) { v->zoom = zoom; v->ox = ox; v->oy = oy; v->fit = false; }      /* same size: the view stays */
    viewer_changed(v);
}

void viewer_add_from(Viewer *v, Viewer *from) {
    for (int i = 0; i < from->layers.n; i++) {
        Layer *l = from->layers.v[i];
        l->born = l->lit = now();
        PUSH(v->layers, l);
        if (!v->selected) v->selected = l;
    }
    mem_free(from->layers.v); mem_free(from);
    extent(v);
    viewer_changed(v);
}
/* the z-stack of a layer that was shown as its projection; that stays, so that going back and forth takes no time */
void viewer_stack_arrived(Viewer *v, Layer *l, Arr stack) {
    arr_free(&l->proj);
    if (l->data.type == stack.type && l->data.h == stack.h && l->data.w == stack.w) l->proj = l->data; else arr_free(&l->data);
    l->data = stack;
    bool first = v->nz <= 1;
    extent(v);
    if (first && v->nz > 1) viewer_best_plane(v);
    viewer_changed(v);
}
/* the plane where the spots are (the middle of the stack without spots), not the blurred first one */
void viewer_best_plane(Viewer *v) {
    double sum = 0; long count = 0;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (l->kind != LAYER_POINTS || !l->has_z) continue;
        for (int k = 0; k < l->points.n; k++) { sum += l->points.v[k].z; count++; }
    }
    v->z = CLAMP(count ? (int)(sum / (double)count + 0.5) : v->nz / 2, 0, MAX(v->nz - 1, 0));
}

static Layer *add(Viewer *v, LayerKind kind, const char *name) {
    Layer *l = NEW(Layer, 1);
    l->name = str_dup(name); l->kind = kind; l->visible = true; l->opacity = 1; l->wanted = -1; l->brush = 10; l->selected = 1; l->z_range = 2;
    l->born = l->lit = now();
    PUSH(v->layers, l);
    if (!v->selected) v->selected = l;
    return l;
}
static void min_max(Arr a, double *lo, double *hi) {
    size_t n = arr_count(a);
    double mn = 1e300, mx = -1e300;
    if (a.type == U16) { const u16 *p = a.p; u16 x = 65535, y = 0; for (size_t i = 0; i < n; i++) { if (p[i] < x) x = p[i]; if (p[i] > y) y = p[i]; } mn = x; mx = y; }
    else if (a.type == U8) { const u8 *p = a.p; u8 x = 255, y = 0; for (size_t i = 0; i < n; i++) { if (p[i] < x) x = p[i]; if (p[i] > y) y = p[i]; } mn = x; mx = y; }
    else { const float *p = a.p; for (size_t i = 0; i < n; i++) { if (p[i] < mn) mn = p[i]; if (p[i] > mx) mx = p[i]; } }
    if (!n || mn > mx) { mn = 0; mx = 1; }
    *lo = mn; *hi = mx;
}
Layer *viewer_add_image(Viewer *v, const char *name, Arr data, const char *colormap) {
    Layer *l = add(v, LAYER_IMAGE, name);
    if (data.type != U8 && data.type != U16 && data.type != F32) { Arr f = arr_to(data, F32); arr_free(&data); data = f; }
    l->data = data;
    l->cmap = viewer_colormap(colormap);
    l->blend = BLEND_ADDITIVE;
    min_max(data, &l->range_lo, &l->range_hi);
    if (l->range_hi <= l->range_lo) l->range_hi = l->range_lo + 1;
    l->lo = l->auto_lo = l->range_lo; l->hi = l->auto_hi = l->range_hi;
    extent(v);
    viewer_changed(v);
    return l;
}
Layer *viewer_add_labels(Viewer *v, const char *name, Arr data, LabelColors colors) {
    Layer *l = add(v, LAYER_LABELS, name);
    l->file_type = data.type;
    if (data.type != U8 && data.type != I32) { Arr f = arr_to(data, I32); arr_free(&data); data = f; }
    l->data = data;
    l->colors = colors;
    l->blend = colors == COLORS_BUDS ? BLEND_TRANSLUCENT : BLEND_ADDITIVE;
    l->opacity = 0.7;
    extent(v);
    viewer_changed(v);
    return l;
}
Layer *viewer_add_points(Viewer *v, const char *name, Symbol symbol) { Layer *l = add(v, LAYER_POINTS, name); l->symbol = symbol; return l; }
Layer *viewer_add_shapes(Viewer *v, const char *name) { return add(v, LAYER_SHAPES, name); }
void viewer_point(Layer *l, double z, double y, double x, double size, Color c, const char *tip, const char *text) {
    VPoint p = { (float)z, (float)y, (float)x, (float)size, c, tip ? str_dup(tip) : NULL, text ? str_dup(text) : NULL, 0, 0, false };
    PUSH(l->points, p);
}
void viewer_shape(Layer *l, ShapeKind kind, double y0, double x0, double y1, double x1, Color edge, Color face, double width) {
    VShape s = { kind, (float)y0, (float)x0, (float)y1, (float)x1, edge, face, (float)width, 0 };
    PUSH(l->shapes, s);
}
void viewer_points_clear(Layer *l) {
    for (int i = 0; i < l->points.n; i++) { mem_free(l->points.v[i].tip); mem_free(l->points.v[i].text); }
    l->points.n = 0;
}
void viewer_shapes_clear(Layer *l) { l->shapes.n = 0; }
Layer *viewer_find(Viewer *v, const char *name) {
    for (int i = 0; i < v->layers.n; i++) if (str_eq(v->layers.v[i]->name, name)) return v->layers.v[i];
    return NULL;
}
void viewer_remove(Viewer *v, Layer *l) {
    for (int i = 0; i < v->layers.n; i++) if (v->layers.v[i] == l) {
        memmove(v->layers.v + i, v->layers.v + i + 1, sizeof(Layer *) * (size_t)(v->layers.n - i - 1));
        v->layers.n--;
        viewer_forget_undo(v);
        if (v->selected == l) v->selected = v->layers.n ? v->layers.v[MIN(i, v->layers.n - 1)] : NULL;
        if (v->lines == l) v->lines = NULL;
        layer_free(l);
        extent(v);
        viewer_changed(v);
        return;
    }
}
void viewer_move_after(Viewer *v, Layer *l, Layer *below) {
    int from = -1;
    for (int i = 0; i < v->layers.n; i++) if (v->layers.v[i] == l) from = i;
    if (from < 0) return;
    memmove(v->layers.v + from, v->layers.v + from + 1, sizeof(Layer *) * (size_t)(v->layers.n - from - 1));
    int to = 0;
    for (int i = 0; i < v->layers.n - 1; i++) if (v->layers.v[i] == below) to = i + 1;
    memmove(v->layers.v + to + 1, v->layers.v + to, sizeof(Layer *) * (size_t)(v->layers.n - 1 - to));
    v->layers.v[to] = l;
    viewer_changed(v);
}
void viewer_select(Viewer *v, Layer *l) {
    v->selected = l;
    if (v->tool != TOOL_PAN && v->tool != TOOL_LINE && !(l && l->kind == LAYER_LABELS && l->editable)) v->tool = TOOL_PAN;
}

/* ---- label masks ---- */
static void dirty(Viewer *v, int x0, int y0, int x1, int y1);
static void dirty_pixels(Viewer *v, const Layer *l, const int *idx, int n) {      /* only the part of the picture that changed is made again */
    int w = l->data.w, h = l->data.h, x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (int i = 0; i < n; i++) {
        int x = idx[i] % w, y = idx[i] / w % h;
        x0 = MIN(x0, x); x1 = MAX(x1, x); y0 = MIN(y0, y); y1 = MAX(y1, y);
    }
    if (n > 0) dirty(v, MAX(x0 - 1, 0), MAX(y0 - 1, 0), x1 + 2, y1 + 2);        /* the outline of the pixels next to them changes too */
}
static inline i32 lab_get(const Layer *l, size_t i) { return l->data.type == U8 ? ((const u8 *)l->data.p)[i] : ((const i32 *)l->data.p)[i]; }
static inline void lab_set(Layer *l, size_t i, i32 value) { if (l->data.type == U8) ((u8 *)l->data.p)[i] = (u8)value; else ((i32 *)l->data.p)[i] = value; }
i32 viewer_label_at(const Layer *l, int z, int y, int x) {
    if (!l->data.p || y < 0 || x < 0 || y >= l->data.h || x >= l->data.w) return 0;
    z = CLAMP(z, 0, l->data.d - 1);
    return lab_get(l, ((size_t)z * (size_t)l->data.h + (size_t)y) * (size_t)l->data.w + (size_t)x);
}
static void dirty(Viewer *v, int x0, int y0, int x1, int y1) {
    v->looks++;
    if (v->dx1 <= v->dx0 || v->dy1 <= v->dy0) { v->dx0 = x0; v->dy0 = y0; v->dx1 = x1; v->dy1 = y1; }
    else { v->dx0 = MIN(v->dx0, x0); v->dy0 = MIN(v->dy0, y0); v->dx1 = MAX(v->dx1, x1); v->dy1 = MAX(v->dy1, y1); }
}
static int group_counter, group_depth;
void viewer_group_begin(Viewer *v) { if (!group_depth++) v->group = ++group_counter; }
void viewer_group_end(Viewer *v) { if (group_depth > 0 && !--group_depth) v->group = 0; }
static void record(Viewer *v, Change c) {
    bool own = !group_depth;
    if (own) viewer_group_begin(v);
    c.group = v->group;
    PUSH(v->undo, c);
    changes_free(v->redo.v, v->redo.n);
    v->redo.n = 0;
    v->edits++;
    if (own) viewer_group_end(v);
}
void viewer_replace(Viewer *v, Layer *l, const void *values) {
    size_t n = arr_count(l->data);
    struct { int *v; int n, cap; } idx = {0};
    struct { i32 *v; int n, cap; } old = {0}, neu = {0};
    for (size_t i = 0; i < n; i++) {
        i32 a = lab_get(l, i), b = l->data.type == U8 ? ((const u8 *)values)[i] : ((const i32 *)values)[i];
        if (a == b) continue;
        PUSH(idx, (int)i); PUSH(old, a); PUSH(neu, b);
        lab_set(l, i, b);
    }
    if (!idx.n) return;
    Change c = { CHANGE_PIXELS, l, 0, idx.n, idx.v, old.v, neu.v, {0}, {0} };
    record(v, c);
    arr_free(&l->proj);
    cells_flash(l, c.idx, c.n, FLASH_EDIT);
    dirty_pixels(v, l, c.idx, c.n);
}
void (*viewer_undone)(void);
static void apply_change(Viewer *v, Change *c, bool undo) {
    if (c->kind == CHANGE_LINE) {
        if (undo) { if (c->layer->shapes.n) { c->layer->shapes.n--; cells_flash_line(&c->shape, FLASH_EDIT); } }
        else { PUSH(c->layer->shapes, c->shape); c->layer->shapes.v[c->layer->shapes.n - 1].born = now(); }
        return;
    }
    if (c->kind == CHANGE_LINE_MOVE) {
        if (c->n >= 0 && c->n < c->layer->shapes.n) { c->layer->shapes.v[c->n] = undo ? c->before : c->shape; cells_flash_line(&c->layer->shapes.v[c->n], FLASH_EDIT); }
        return;
    }
    const i32 *values = undo ? c->old : c->neu;
    for (int i = 0; i < c->n; i++) lab_set(c->layer, (size_t)c->idx[i], values[i]);
    arr_free(&c->layer->proj);
    cells_flash(c->layer, c->idx, c->n, FLASH_EDIT);
    dirty_pixels(v, c->layer, c->idx, c->n);
}
static void step_history(Viewer *v, bool undo) {
    __typeof__(v->undo) *from = undo ? &v->undo : &v->redo, *to = undo ? &v->redo : &v->undo;
    if (!from->n) return;
    int group = from->v[from->n - 1].group;
    bool cells = false;
    while (from->n && from->v[from->n - 1].group == group) {
        Change c = from->v[--from->n];
        apply_change(v, &c, undo);
        cells |= c.kind == CHANGE_PIXELS && c.layer->data.type == I32;
        PUSH(*to, c);
    }
    v->edits++;
    if (cells && viewer_undone) viewer_undone();
}
void viewer_undo(Viewer *v) { step_history(v, true); }
static void drop_lines(__typeof__(((Viewer *)0)->undo) *list) {
    int n = 0;
    for (int i = 0; i < list->n; i++) if (list->v[i].kind != CHANGE_LINE && list->v[i].kind != CHANGE_LINE_MOVE) list->v[n++] = list->v[i];
    list->n = n;
}
void viewer_lines_clear(Viewer *v) {
    if (!v->lines) return;
    v->lines->shapes.n = 0;
    drop_lines(&v->undo); drop_lines(&v->redo);
}
void viewer_redo(Viewer *v) { step_history(v, false); }

static size_t plane_base(const Viewer *v, const Layer *l) { return l->data.d > 1 ? (size_t)CLAMP(v->z, 0, l->data.d - 1) * (size_t)l->data.h * (size_t)l->data.w : 0; }
static void touch(Viewer *v, Layer *l, size_t i, i32 value) {
    i32 old = lab_get(l, i);
    if (old == value) return;
    if (!v->touched[i]) { v->touched[i] = 1; PUSH(v->stroke_idx, (int)i); PUSH(v->stroke_old, old); }
    lab_set(l, i, value);
}
static void paint_disc(Viewer *v, Layer *l, double fy, double fx, i32 value) {
    double r = MAX(l->brush, 1) / 2.0;
    int y0 = MAX((int)floor(fy - r), 0), y1 = MIN((int)ceil(fy + r), l->data.h - 1);
    int x0 = MAX((int)floor(fx - r), 0), x1 = MIN((int)ceil(fx + r), l->data.w - 1);
    size_t base = plane_base(v, l);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        double dy = y + 0.5 - fy, dx = x + 0.5 - fx;
        if (dy * dy + dx * dx <= r * r || (y == (int)fy && x == (int)fx)) touch(v, l, base + (size_t)y * (size_t)l->data.w + (size_t)x, value);
    }
    if (x1 >= x0 && y1 >= y0) dirty(v, x0, y0, x1 + 1, y1 + 1);
}
static void paint_line(Viewer *v, Layer *l, double y0, double x0, double y1, double x1, i32 value) {
    double len = hypot(y1 - y0, x1 - x0), step = MAX(MAX(l->brush, 1) / 4.0, 0.5);
    int n = MAX((int)ceil(len / step), 1);
    for (int i = 1; i <= n; i++) paint_disc(v, l, y0 + (y1 - y0) * i / n, x0 + (x1 - x0) * i / n, value);
}
static void flood(Viewer *v, Layer *l, int y, int x, i32 value) {
    if (y < 0 || x < 0 || y >= l->data.h || x >= l->data.w) return;
    size_t base = plane_base(v, l);
    int w = l->data.w, h = l->data.h;
    i32 old = lab_get(l, base + (size_t)y * (size_t)w + (size_t)x);
    if (old == value) return;
    struct { int *v; int n, cap; } todo = {0};
    PUSH(todo, y * w + x);
    touch(v, l, base + (size_t)(y * w + x), value);
    while (todo.n) {
        int p = todo.v[--todo.n], py = p / w, px = p % w;
        static const int dy[4] = { -1, 1, 0, 0 }, dx[4] = { 0, 0, -1, 1 };
        for (int d = 0; d < 4; d++) {
            int yy = py + dy[d], xx = px + dx[d];
            if (yy < 0 || xx < 0 || yy >= h || xx >= w) continue;
            size_t q = base + (size_t)yy * (size_t)w + (size_t)xx;
            if (lab_get(l, q) != old) continue;
            touch(v, l, q, value);
            PUSH(todo, yy * w + xx);
        }
    }
    mem_free(todo.v);
    dirty(v, 0, 0, w, h);
}
static void stroke_begin(Viewer *v, Layer *l) {
    mem_free(v->touched);
    v->touched = NEW(u8, arr_count(l->data));
    v->stroke_idx.n = v->stroke_old.n = 0;
    v->stroke = true;
}
static void stroke_end(Viewer *v, Layer *l) {
    v->stroke = false;
    int n = v->stroke_idx.n;
    if (!n) return;
    Change c = { CHANGE_PIXELS, l, 0, n, NEW_RAW(int, n), NEW_RAW(i32, n), NEW_RAW(i32, n), {0}, {0} };
    memcpy(c.idx, v->stroke_idx.v, sizeof(int) * (size_t)n);
    memcpy(c.old, v->stroke_old.v, sizeof(i32) * (size_t)n);
    for (int i = 0; i < n; i++) c.neu[i] = lab_get(l, (size_t)c.idx[i]);
    record(v, c);
    arr_free(&l->proj);
}

/* ---- combining the image and label layers ---- */
static const void *shown_plane(Viewer *v, Layer *l) {
    if (l->data.d <= 1) return l->data.p;
    if (v->max_proj) {
        if (!l->proj.p) l->proj = max_project(l->data);
        return l->proj.p;
    }
    return arr_plane(l->data, CLAMP(v->z, 0, l->data.d - 1));
}
static void make_lut(Layer *l) {
    int n = l->data.type == U8 ? 256 : 65536;
    if (l->lut && l->lut_lo == l->lo && l->lut_hi == l->hi) return;
    if (!l->lut) l->lut = NEW_RAW(u8, 65536);
    double span = l->hi > l->lo ? l->hi - l->lo : 1;
    for (int i = 0; i < n; i++) { double t = (i - l->lo) / span; l->lut[i] = (u8)(CLAMP(t, 0, 1) * 255 + 0.5); }
    l->lut_lo = l->lo; l->lut_hi = l->hi;
}
typedef struct { Viewer *v; const void *plane[64]; Layer *layer[64]; int n, x0, y0, x1, y1, rows; int mix[64]; Color color[64]; const u8 *curve[64]; double bend[64]; bool skip[64]; u32 *out; int out_w; } CompJob;
/* ---- the channels balanced for what is shown together (display only) ----
   A gray picture (DIC) under coloured channels is dimmed, the more the more channels lie on it, so that their colours
   are not washed out to white. A dark colour (blue most of all, the usual one for DAPI) is drawn a little lighter, in
   the same hue, so that it can be told from black. A layer whose opacity, contrast, colour or blending was set by hand
   is left exactly as set, whatever is switched on or off, until "auto" is pressed for it. The contrast limits are never
   touched. "balance_channels": false in the settings turns it off. */
static Color clear_color(Color c) {
    int r = (int)(c >> 16 & 255), g = (int)(c >> 8 & 255), b = (int)(c & 255);
    double light = 0.2126 * r + 0.7152 * g + 0.0722 * b, wanted = 70;
    if (light >= wanted || !(r | g | b)) return c;
    double room = 0.2126 * (255 - r) + 0.7152 * (255 - g) + 0.0722 * (255 - b);
    double f = room > 0 ? (wanted - light) / room : 0;       /* the same share of the way to white for the three */
    r += (int)((255 - r) * f + 0.5); g += (int)((255 - g) * f + 0.5); b += (int)((255 - b) * f + 0.5);
    return 0xff000000u | (u32)r << 16 | (u32)g << 8 | (u32)b;
}
static void balance(CompJob *j) {
    bool on = json_true(viewer_setting("balance_channels"), true);
    int coloured = 0;
    for (int k = 0; k < j->n; k++) if (j->layer[k]->kind == LAYER_IMAGE && j->layer[k]->cmap != 0) coloured++;
    /* outlines of cells and spots drawn over the picture: the gray picture steps back a little more, so that they read */
    bool marked = false;
    for (int i = 0; i < j->v->layers.n; i++) {
        const Layer *o = j->v->layers.v[i];
        if (o->visible && o->opacity > 0 && (o->kind == LAYER_LABELS || (o->kind == LAYER_POINTS && o->points.n > 0))) marked = true;
    }
    static const int gray_share[] = { 256, 216, 192, 172, 156 };              /* of 256, under 0, 1, 2, 3, 4 or more coloured channels */
    /* with several coloured channels the faint glow of each is held back a little (a curve between its two limits,
       which stay where they are), so that the glows of the cells do not add up to white and the spots stand out */
    static const double bend[] = { 1, 1, 1.15, 1.3, 1.4 };
    static u8 curves[5][256];
    static bool made;
    if (!made) {
        for (int c = 0; c < 5; c++) for (int i = 0; i < 256; i++) curves[c][i] = (u8)(pow(i / 255.0, bend[c]) * 255 + 0.5);
        made = true;
    }
    for (int k = 0; k < j->n; k++) {
        Layer *l = j->layer[k];
        j->mix[k] = 256; j->color[k] = l->kind == LAYER_IMAGE ? cmap_colors[l->cmap] : 0;
        j->curve[k] = NULL; j->bend[k] = 1;
        if (!on || l->kind != LAYER_IMAGE || l->by_hand) continue;
        if (l->cmap == 0) { if (l->blend == BLEND_ADDITIVE) j->mix[k] = gray_share[MIN(coloured, 4)] * (marked && coloured ? 200 : 256) >> 8; }
        else {
            j->color[k] = clear_color(j->color[k]);
            bool automatic = l->lo == l->auto_lo && l->hi == l->auto_hi;      /* limits set by hand are shown as set */
            if (automatic && coloured >= 2 && l->blend == BLEND_ADDITIVE) { j->curve[k] = curves[MIN(coloured, 4)]; j->bend[k] = bend[MIN(coloured, 4)]; }
        }
    }
}
static void comp_rows(void *ctx, int band) {
    CompJob *j = ctx;
    int w = j->x1 - j->x0;
    int *acc = malloc(sizeof(int) * 3 * (size_t)w);
    if (!acc) return;
    int ya = j->y0 + band * j->rows, yb = MIN(ya + j->rows, j->y1);
    for (int y = ya; y < yb; y++) {
        memset(acc, 0, sizeof(int) * 3 * (size_t)w);
        for (int k = 0; k < j->n; k++) {
            Layer *l = j->layer[k];
            if (y >= l->data.h || j->skip[k]) continue;
            int lw = l->data.w, xe = MIN(j->x1, lw);
            int op = (int)(l->opacity * 256 + 0.5) * j->mix[k] >> 8;
            if (l->kind == LAYER_IMAGE) {
                Color c = j->color[k];
                int cr = (int)(c >> 16 & 255) * op >> 8, cg = (int)(c >> 8 & 255) * op >> 8, cb = (int)(c & 255) * op >> 8;
                double span = l->hi > l->lo ? l->hi - l->lo : 1;
                const u8 *bent = j->curve[k];
                for (int x = j->x0; x < xe; x++) {
                    int t;
                    size_t i = (size_t)y * (size_t)lw + (size_t)x;
                    if (l->data.type == U16) t = l->lut[((const u16 *)j->plane[k])[i]];
                    else if (l->data.type == U8) t = l->lut[((const u8 *)j->plane[k])[i]];
                    else { double f = (((const float *)j->plane[k])[i] - l->lo) / span; t = (int)(CLAMP(f, 0, 1) * 255 + 0.5); }
                    if (bent) t = bent[t];
                    int *a = acc + 3 * (x - j->x0);
                    if (l->blend == BLEND_ADDITIVE) { a[0] += t * cr >> 8; a[1] += t * cg >> 8; a[2] += t * cb >> 8; }
                    else {
                        a[0] = (MIN(a[0], 255) * (256 - op) >> 8) + (t * cr >> 8); a[1] = (MIN(a[1], 255) * (256 - op) >> 8) + (t * cg >> 8);
                        a[2] = (MIN(a[2], 255) * (256 - op) >> 8) + (t * cb >> 8);
                    }
                }
            } else {
                const u8 *p8 = l->data.type == U8 ? j->plane[k] : NULL;
                const i32 *p32 = p8 ? NULL : j->plane[k];
                int lh = l->data.h;
#define LAB(yy, xx) (p8 ? (i32)p8[(size_t)(yy) * (size_t)lw + (size_t)(xx)] : p32[(size_t)(yy) * (size_t)lw + (size_t)(xx)])
                for (int x = j->x0; x < xe; x++) {
                    i32 value = LAB(y, x);
                    if (!value) continue;
                    Color c;
                    int alpha = op;
                    if (l->colors == COLORS_BUDS) {
                        if (value == 1) c = 0xffff0000;
                        else if (value == 3) { c = 0xffffffff; alpha = op / 4; }
                        else continue;
                    } else c = viewer_label_color(value);
                    /* a soft tint with a crisp outline in the same colour; "outlines only" leaves the tint out */
                    bool edge = (x > 0 && LAB(y, x - 1) != value) || (x + 1 < lw && LAB(y, x + 1) != value) ||
                                (y > 0 && LAB(y - 1, x) != value) || (y + 1 < lh && LAB(y + 1, x) != value);
                    if (l->contour && !edge) continue;
                    bool outline = edge && !(l->colors == COLORS_BUDS && value == 3);
                    if (outline) alpha = MIN(alpha * 2 + 110, 256);
                    int *a = acc + 3 * (x - j->x0);
                    int cr = (int)(c >> 16 & 255), cg = (int)(c >> 8 & 255), cb = (int)(c & 255);
                    if (l->blend == BLEND_ADDITIVE && !outline) { a[0] += cr * alpha >> 8; a[1] += cg * alpha >> 8; a[2] += cb * alpha >> 8; }
                    else {
                        a[0] = (MIN(a[0], 255) * (256 - alpha) + cr * alpha) >> 8; a[1] = (MIN(a[1], 255) * (256 - alpha) + cg * alpha) >> 8;
                        a[2] = (MIN(a[2], 255) * (256 - alpha) + cb * alpha) >> 8;
                    }
                }
#undef LAB
            }
        }
        u32 *out = j->out + (size_t)y * (size_t)j->out_w + j->x0;
        for (int x = 0; x < w; x++) {
            int r = MIN(acc[3 * x], 255), g = MIN(acc[3 * x + 1], 255), b = MIN(acc[3 * x + 2], 255);
            out[x] = (u32)r << 16 | (u32)g << 8 | (u32)b;
        }
    }
    free(acc);
}
static void composite(Viewer *v) {
    if (v->comp_w != v->w || v->comp_h != v->h || !v->comp) {
        mem_free(v->comp);
        for (int i = 0; i < 3; i++) { mem_free(v->mip[i]); v->mip[i] = NULL; }
        v->comp_w = v->w; v->comp_h = v->h;
        v->comp = NEW(u32, (size_t)MAX(v->w, 1) * (size_t)MAX(v->h, 1));
        v->comp_all = true;
    }
    if (v->comp_all) { v->dx0 = v->dy0 = 0; v->dx1 = v->w; v->dy1 = v->h; }
    v->comp_all = false;
    if (v->dx1 <= v->dx0 || v->dy1 <= v->dy0) return;
    CompJob j = { .v = v, .x0 = MAX(v->dx0, 0), .y0 = MAX(v->dy0, 0), .x1 = MIN(v->dx1, v->w), .y1 = MIN(v->dy1, v->h), .out = v->comp, .out_w = v->comp_w };
    for (int i = 0; i < v->layers.n && j.n < 64; i++) {
        Layer *l = v->layers.v[i];
        if (!l->visible || !l->data.p || l->opacity <= 0 || (l->kind != LAYER_IMAGE && l->kind != LAYER_LABELS)) continue;
        if (l->kind == LAYER_IMAGE && l->data.type != F32) make_lut(l);
        j.plane[j.n] = shown_plane(v, l);
        j.layer[j.n++] = l;
    }
    balance(&j);
    v->dx0 = v->dy0 = v->dx1 = v->dy1 = 0;
    if (j.x1 <= j.x0 || j.y1 <= j.y0) return;
    int rows = j.y1 - j.y0;
    j.rows = rows * (j.x1 - j.x0) < 100000 ? rows : MAX(rows / (cpu_count() * 4) + 1, 16);
    parallel_draw((rows + j.rows - 1) / j.rows, comp_rows, &j);
    v->mips_old = true;
}
/* ---- the same for the 3D view: what has one plane as a picture, the z-stacks apart ---- */
bool viewer_stack_to_come(const Viewer *v, const Layer *l) { return v->projections && l->kind == LAYER_IMAGE && l->data.d <= 1 && !l->flat; }
bool viewer_stack_missing(const Viewer *v) {
    for (int i = 0; i < v->layers.n; i++) if (v->layers.v[i]->visible && viewer_stack_to_come(v, v->layers.v[i])) return true;
    return false;
}
int viewer_flat_picture(Viewer *v, u32 *out, StackLook *stacks, int most) {
    CompJob j = { .v = v, .x1 = v->w, .y1 = v->h, .out = out, .out_w = v->w };
    for (int i = 0; i < v->layers.n && j.n < 64; i++) {
        Layer *l = v->layers.v[i];
        if (!l->visible || !l->data.p || l->opacity <= 0 || (l->kind != LAYER_IMAGE && l->kind != LAYER_LABELS)) continue;
        j.skip[j.n] = (l->kind == LAYER_IMAGE && l->data.d > 1) || viewer_stack_to_come(v, l);
        if (out && !j.skip[j.n] && l->kind == LAYER_IMAGE && l->data.type != F32) make_lut(l);
        j.plane[j.n] = j.skip[j.n] ? NULL : shown_plane(v, l);
        j.layer[j.n++] = l;
    }
    balance(&j);
    int n = 0;
    for (int k = 0; k < j.n && n < most; k++) {
        const Layer *l = j.layer[k];
        if (l->kind != LAYER_IMAGE || l->data.d <= 1) continue;
        stacks[n++] = (StackLook){ j.layer[k], l->lo, l->hi, j.bend[k], l->opacity * j.mix[k] / 256, j.color[k], l->blend == BLEND_TRANSLUCENT };
    }
    j.rows = MAX(v->h / (cpu_count() * 4) + 1, 16);
    if (out && v->w > 0 && v->h > 0) parallel_draw((v->h + j.rows - 1) / j.rows, comp_rows, &j);
    return n;
}
void viewer_picture(Viewer *v, u32 *out, bool masks) {
    CompJob j = { .v = v, .x1 = v->w, .y1 = v->h, .out = out, .out_w = v->w };
    for (int i = 0; i < v->layers.n && j.n < 64; i++) {
        Layer *l = v->layers.v[i];
        if (!l->visible || !l->data.p || l->opacity <= 0 || !(l->kind == LAYER_IMAGE || (masks && l->kind == LAYER_LABELS))) continue;
        if (l->kind == LAYER_IMAGE && l->data.type != F32) make_lut(l);
        j.plane[j.n] = shown_plane(v, l);
        j.layer[j.n++] = l;
    }
    balance(&j);
    j.rows = MAX(v->h / (cpu_count() * 4) + 1, 16);
    if (v->w > 0 && v->h > 0) parallel_draw((v->h + j.rows - 1) / j.rows, comp_rows, &j);
}
/* smaller copies for when the image is shown much smaller than it is (every pixel is the mean of 2 x 2) */
static void make_mips(Viewer *v) {
    const u32 *src = v->comp;
    int w = v->comp_w, h = v->comp_h;
    for (int m = 0; m < 3; m++) {
        int mw = MAX(w / 2, 1), mh = MAX(h / 2, 1);
        if (!v->mip[m]) v->mip[m] = NEW_RAW(u32, (size_t)mw * (size_t)mh);
        for (int y = 0; y < mh; y++) {
            const u32 *a = src + (size_t)MIN(2 * y, h - 1) * (size_t)w, *b = src + (size_t)MIN(2 * y + 1, h - 1) * (size_t)w;
            u32 *o = v->mip[m] + (size_t)y * (size_t)mw;
            for (int x = 0; x < mw; x++) {
                int x0 = MIN(2 * x, w - 1), x1 = MIN(2 * x + 1, w - 1);
                u32 p = a[x0], q = a[x1], r = b[x0], s = b[x1];
                u32 rb = ((p & 0xff00ff) + (q & 0xff00ff) + (r & 0xff00ff) + (s & 0xff00ff) + 0x020002) >> 2 & 0xff00ff;
                u32 g = ((p & 0x00ff00) + (q & 0x00ff00) + (r & 0x00ff00) + (s & 0x00ff00) + 0x000200) >> 2 & 0x00ff00;
                o[x] = rb | g;
            }
        }
        src = v->mip[m]; w = mw; h = mh;
    }
    v->mips_old = false;
}

typedef struct { Viewer *v; Rect r; u32 *px; int pw; const u32 *src; int sw, sh; double zoom, ox, oy; int *xmap; int rows; } BlitJob;
static void blit_rows(void *ctx, int band) {
    BlitJob *j = ctx;
    int ya = j->r.y + band * j->rows, yb = MIN(ya + j->rows, j->r.y + j->r.h);
    for (int sy = ya; sy < yb; sy++) {
        u32 *out = j->px + (size_t)sy * (size_t)j->pw + j->r.x;
        int iy = (int)floor(j->oy + (sy - j->r.y + 0.5) / j->zoom);
        if (iy < 0 || iy >= j->sh) { for (int x = 0; x < j->r.w; x++) out[x] = T.canvas & 0xffffff; continue; }
        const u32 *row = j->src + (size_t)iy * (size_t)j->sw;
        for (int x = 0; x < j->r.w; x++) out[x] = j->xmap[x] < 0 ? (T.canvas & 0xffffff) : row[j->xmap[x]];
    }
}

/* ---- the canvas ---- */
static double sx_of(const Viewer *v, double x) { return v->canvas.x + (x - v->ox) * v->zoom; }
static double sy_of(const Viewer *v, double y) { return v->canvas.y + (y - v->oy) * v->zoom; }

static void fit(Viewer *v, Rect r) {
    if (v->w <= 0 || v->h <= 0 || r.w <= 0 || r.h <= 0) { v->zoom = 1; v->ox = v->oy = 0; return; }
    v->zoom = MIN((double)(r.w - S(16)) / v->w, (double)(r.h - S(16)) / v->h);
    if (v->zoom <= 0) v->zoom = 0.01;
    v->zoom *= view3d_room();
    v->ox = v->w / 2.0 - r.w / 2.0 / v->zoom;
    v->oy = v->h / 2.0 - r.h / 2.0 / v->zoom;
}
static void zoom_at(Viewer *v, double factor, int mx, int my);
/* the wheel sets where the zoom goes; it glides there in about 0.15 s, the point under the mouse stays where it is */
static void zoom_by_wheel(Viewer *v, double factor, int mx, int my) {
    if (!ui_motion) { zoom_at(v, factor, mx, my); return; }
    v->want_zoom = CLAMP((v->want_zoom > 0 ? v->want_zoom : v->zoom) * factor, 0.02, 64);
    v->zoom_mx = mx; v->zoom_my = my;
    if (!v->zoom_t) v->zoom_t = ui_time() - 1 / 60.0;
}
static void zoom_glide(Viewer *v) {
    if (v->want_zoom <= 0) return;
    double dt = CLAMP(ui_time() - v->zoom_t, 0, 0.1), left = log(v->want_zoom / v->zoom);
    v->zoom_t = ui_time();
    if (fabs(left) < 0.004) { zoom_at(v, v->want_zoom / v->zoom, v->zoom_mx, v->zoom_my); v->want_zoom = v->zoom_t = 0; ui_moving(); return; }
    zoom_at(v, exp(left * (1 - exp(-dt / 0.045))), v->zoom_mx, v->zoom_my);
    ui_moving();
}
/* the view glides so that this part of the image comes to the middle; the zoom only changes when the part would be tiny
   or would not fit */
void viewer_go_to(Viewer *v, int y0, int x0, int y1, int x1) {
    Rect r = v->canvas;
    if (r.w <= 0 || r.h <= 0 || v->w <= 0) return;
    double size = MAX(MAX(y1 - y0, x1 - x0), 1), room = MIN(r.w, r.h), zoom = CLAMP(v->zoom, room * 0.2 / size, room * 0.6 / size);
    v->go_from[0] = log(v->zoom); v->go_from[1] = v->oy + r.h / 2.0 / v->zoom; v->go_from[2] = v->ox + r.w / 2.0 / v->zoom;
    v->go_to[0] = log(CLAMP(zoom, 0.02, 64)); v->go_to[1] = (y0 + y1) / 2.0; v->go_to[2] = (x0 + x1) / 2.0;
    v->go_since = now();
    v->want_zoom = v->zoom_t = 0; v->fit = false;
    ui_refresh();
}
static void go_glide(Viewer *v) {
    if (!v->go_since) return;
    double t = ui_since(v->go_since, 0.38), e = t < 0.5 ? 4 * t * t * t : 1 - 4 * (1 - t) * (1 - t) * (1 - t), z = exp(v->go_from[0] + (v->go_to[0] - v->go_from[0]) * e);
    /* the point in the middle moves with the size of what is shown, so that the picture runs evenly while the zoom changes */
    double za = exp(v->go_from[0]), zb = exp(v->go_to[0]), k = fabs(zb - za) < 1e-6 * za ? e : (1 / za - 1 / z) / (1 / za - 1 / zb);
    v->zoom = z;
    v->oy = v->go_from[1] + (v->go_to[1] - v->go_from[1]) * k - v->canvas.h / 2.0 / z;
    v->ox = v->go_from[2] + (v->go_to[2] - v->go_from[2]) * k - v->canvas.w / 2.0 / z;
    if (t >= 1) v->go_since = 0;
}
static void zoom_at(Viewer *v, double factor, int mx, int my) {
    if (view3d_zoom_at(v, factor, mx, my)) return;
    double ix = v->ox + (mx - v->canvas.x) / v->zoom, iy = v->oy + (my - v->canvas.y) / v->zoom;
    double z = CLAMP(v->zoom * factor, 0.02, 64);
    v->zoom = z;
    v->ox = ix - (mx - v->canvas.x) / z;
    v->oy = iy - (my - v->canvas.y) / z;
}

static void text_outlined(int x, int y, const char *s, int style, Color c) {
    int d = MAX(S(1), 1);
    draw_text(x - d, y, s, style, 0xc0000000); draw_text(x + d, y, s, style, 0xc0000000);
    draw_text(x, y - d, s, style, 0xc0000000); draw_text(x, y + d, s, style, 0xc0000000);
    draw_text(x, y, s, style, c);
}
/* The spots of a full field are tens of thousands of small rings and dots: each shape is worked out once for sixteen
   places within a pixel (a quarter of a pixel apart) and then stamped, by all cores, each its own band of the canvas. */
typedef struct { int side; u8 *dark, *light; } Stamp;       /* how much of each pixel is covered: by the dark rim, by the marker */
enum { STAMP_SIZES = 9 };                                   /* 0..8 eighths: new spots grow */
typedef struct {
    const Viewer *v; const Layer *l; Rect cl; u32 *px; int pw, bands;
    Stamp stamp[STAMP_SIZES][16];
    bool by_z, fresh;
    double rim;                                              /* strength of the dark rim */
    double strength;                                         /* see ring_strength */
} StampJob;
static double ring_cover(double d, double radius, double width) {
    double out = radius + width / 2, in = radius - width / 2, c = CLAMP(out - d + 0.5, 0, 1);
    return in > 0 ? c - CLAMP(in - d + 0.5, 0, 1) : c;
}
/* A dot: seen from afar small and a little see-through, so that thousands of them do not hide the cells; crisp once zoomed in. */
static double dot_radius(double half) { return CLAMP(half * 0.32, 1.15 * ui_scale, 3.5 * ui_scale); }
static double dot_near(double half) { return ui_smooth(CLAMP((half / ui_scale - 2.5) / 6, 0, 1)); }
static double dot_strength(double half) { return 0.66 + 0.34 * dot_near(half); }
static double dot_rim(double half) { return 0.2 + 0.25 * dot_near(half); }
static void stamp_make(StampJob *j, double half) {
    double thin = MAX(1.5 * ui_scale, 1.0);
    const Layer *l = j->l;
    for (int s = 0; s < STAMP_SIZES; s++) {
        double h = half * s / (STAMP_SIZES - 1), rad, ring;
        if (l->symbol == SYM_DOT) { rad = dot_radius(h); ring = 0; }
        else {
            rad = l->symbol == SYM_RING ? MAX(h, 4.5 * ui_scale) : CLAMP(h, 4 * ui_scale, 11 * ui_scale);
            ring = l->symbol == SYM_RING ? MAX(thin, rad * 0.22) : MAX(1.3 * ui_scale, 1);
        }
        if (!j->fresh && s < STAMP_SIZES - 1) continue;
        int r = (int)ceil(rad + ring / 2 + 0.7 * ui_scale + 1.5) + 1, side = 2 * r + 1;
        if (l->symbol == SYM_DOT) { r = (int)ceil(rad + ui_scale + 1) + 1; side = 2 * r + 1; }
        for (int q = 0; q < 16; q++) {
            Stamp *t = &j->stamp[s][q];
            t->side = side;
            t->dark = NEW(u8, 2 * side * side); t->light = t->dark + side * side;
            double cx = r + (q % 4 + 0.5) / 4, cy = r + (q / 4 + 0.5) / 4;
            for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
                double d = hypot(x + 0.5 - cx, y + 0.5 - cy);
                double a = l->symbol == SYM_DOT ? CLAMP(rad + 0.8 * ui_scale - d + 0.5, 0, 1) : ring_cover(d, rad, ring + 1.4 * ui_scale);
                double b = l->symbol == SYM_DOT ? CLAMP(rad - d + 0.5, 0, 1) : ring_cover(d, rad, ring);
                t->dark[y * side + x] = (u8)(a * 255 + 0.5); t->light[y * side + x] = (u8)(b * 255 + 0.5);
            }
        }
    }
}
static void stamp_band(void *ctx, int band) {
    StampJob *j = ctx;
    const Viewer *v = j->v;
    const Layer *l = j->l;
    int ya = j->cl.y + (int)((i64)j->cl.h * band / j->bands), yb = j->cl.y + (int)((i64)j->cl.h * (band + 1) / j->bands);
    int xa = j->cl.x, xb = j->cl.x + j->cl.w;
    double t0 = ui_time() - l->born;
    for (int k = 0; k < l->points.n; k++) {
        const VPoint *p = &l->points.v[k];
        double y = sy_of(v, p->y + 0.5), x = sx_of(v, p->x + 0.5), alpha = l->opacity * j->strength;
        if (y < ya - 80 || y > yb + 80 || x < xa - 80 || x > xb + 80) continue;
        if (j->by_z) {
            double dz = fabs(p->z - v->z);
            if (dz > l->z_range + 0.01) continue;
            alpha *= 1 - 0.7 * dz / (l->z_range + 1);
        }
        int size = STAMP_SIZES - 1;
        if (j->fresh) {
            double t = (t0 - ((u32)k * 2654435761u >> 16) / 65536.0 * 0.6) / 0.3;
            if (t <= 0) continue;
            if (t < 1) { size = CLAMP((int)(ui_spring(t) * (STAMP_SIZES - 1) + 0.5), 1, STAMP_SIZES - 1); alpha *= ui_smooth(t); }
        }
        int ix = (int)floor(x), iy = (int)floor(y);
        const Stamp *t = &j->stamp[size][(int)((y - iy) * 4) * 4 + (int)((x - ix) * 4)];
        int r = t->side / 2, x0 = MAX(ix - r, xa), x1 = MIN(ix + r + 1, xb), y0 = MAX(iy - r, ya), y1 = MIN(iy + r + 1, yb);
        u32 light = (u32)(CLAMP(alpha * (p->color >> 24) / 255.0, 0, 1) * 256 + 0.5), dark = (u32)(CLAMP(alpha * j->rim, 0, 1) * 256 + 0.5);
        u32 crb = p->color & 0xff00ff, cg = p->color & 0x00ff00;
        for (int yy = y0; yy < y1; yy++) {
            u32 *out = j->px + (size_t)yy * (size_t)j->pw;
            const u8 *a = t->dark + (yy - iy + r) * t->side + r - ix, *b = t->light + (yy - iy + r) * t->side + r - ix;
            for (int xx = x0; xx < x1; xx++) {
                if (!a[xx] && !b[xx]) continue;
                u32 q = out[xx], m = 256 - (a[xx] * dark / 255), n = b[xx] * light / 255;
                u32 rb = (q & 0xff00ff) * m >> 8 & 0xff00ff, g = (q & 0x00ff00) * m >> 8 & 0x00ff00;
                m = 256 - n;
                out[xx] = ((crb * n + rb * m) >> 8 & 0xff00ff) | ((cg * n + g * m) >> 8 & 0x00ff00);
            }
        }
    }
}
/* Rings of a quiet layer: not there while the whole image is in view (the dots say where the spots are), coming up
   while zooming in, and always there for the layer that is selected in the list. */
static double ring_strength(const Viewer *v, const Layer *l) {
    if (!l->quiet || l == v->selected || !l->points.n) return 1;
    double half = l->points.v[0].size * v->zoom / 2;
    return ui_smooth(CLAMP((half - 8 * ui_scale) / (5 * ui_scale), 0, 1));
}
/* The corners of a box, as the focus frame of a camera: they say where to look and leave the cell itself free.
   near 0..1: the mouse is on it, the corners reach for each other */
void viewer_corners(double x0, double y0, double x1, double y1, Color c, double near) {
    double side = MIN(x1 - x0, y1 - y0), len = CLAMP(side * 0.2, 4 * ui_scale, 13 * ui_scale), width = MAX((1.5 + 0.5 * near) * ui_scale, 1.2), out = 2 * ui_scale;
    len = MIN(len + side * 0.08 * near, side / 2);
    x0 -= out; y0 -= out; x1 += out; y1 += out;
    for (int pass = 0; pass < 2; pass++) {
        double w = pass ? width : width + 1.6 * ui_scale, e = w / 2;
        Color k = pass ? c : color_alpha(0xff000000, (c >> 24) / 255.0 * 0.4);
        for (int q = 0; q < 4; q++) {
            double x = q & 1 ? x1 : x0, y = q & 2 ? y1 : y0, dx = q & 1 ? -1 : 1, dy = q & 2 ? -1 : 1;
            /* the second leg starts beside the first: where both lie a see-through colour would be twice as strong */
            draw_line(x - dx * e, y, x + dx * len, y, w, k);
            draw_line(x, y + dy * e, x, y + dy * len, w, k);
        }
    }
}
/* the phase of a cell: its letters, in a tint of their own */
Color viewer_phase_color(const char *phase) { return str_eq(phase, "S") ? 0xff86dcc8 : str_eq(phase, "G2") ? 0xffc6b0f7 : str_eq(phase, "M") ? 0xfff7b491 : 0xffc9ced6; }
Rect viewer_phase(double x, double y, const char *phase, double alpha) {
    int style = FONT_NORMAL | FONT_BOLD, w = text_width(phase, style), h = line_height(style);
    Rect b = rect((int)floor(x - w / 2.0 + 0.5), (int)floor(y - h / 2.0 + 0.5), w, h);
    /* a shadow in the shape of the letters: they read on anything and stay letters, not a plate with letters on it */
    for (int ring = 2; ring >= 1; ring--) for (int k = 0; k < 8; k++) {
        double d = ring * ui_scale, a = k * 0.785398;
        draw_text((int)floor(b.x + d * cos(a) + 0.5), (int)floor(b.y + d * sin(a) + 0.5), phase, style, color_alpha(0xff0a0b0d, alpha * (ring == 2 ? 0.16 : 0.4)));
    }
    draw_text(b.x, b.y, phase, style, color_alpha(viewer_phase_color(phase), alpha));
    return b;
}
void viewer_text(int x, int y, const char *s, Color c) { text_outlined(x, y, s, FONT_SMALL | FONT_BOLD, c); }
static bool draw_stamped(const Viewer *v, const Layer *l, bool by_z, bool fresh) {
    if (l->points.n < 400 || (l->symbol != SYM_DOT && l->symbol != SYM_DISC && l->symbol != SYM_RING) || l->points.v[0].tip) return false;
    float size = l->points.v[0].size;
    for (int k = 1; k < l->points.n; k++) if (l->points.v[k].size != size) return false;
    double half = size * v->zoom / 2;
    if (l->symbol == SYM_RING && half > 40 * ui_scale) return false;
    StampJob j = { .v = v, .l = l, .cl = clip_now(), .by_z = by_z, .fresh = fresh, .rim = l->symbol == SYM_DOT ? dot_rim(half) : 0.3, .strength = ring_strength(v, l) * (l->symbol == SYM_DOT ? dot_strength(half) : 1), .bands = MIN(cpu_count(), 16) };
    j.px = ui_pixels(&j.pw);
    if (j.cl.w <= 0 || j.cl.h <= 0) return true;
    stamp_make(&j, half);
    parallel_draw(j.bands, stamp_band, &j);
    for (int s = 0; s < STAMP_SIZES; s++) for (int q = 0; q < 16; q++) mem_free(j.stamp[s][q].dark);
    return true;
}
/* the layers with a picture, in the part cl of the canvas r */
static void draw_picture(Viewer *v, Rect r, Rect cl) {
    composite(v);
    int level = v->zoom <= 0.125 ? 3 : v->zoom <= 0.25 ? 2 : v->zoom <= 0.5 ? 1 : 0;
    if (level && v->mips_old) make_mips(v);
    BlitJob j = { .v = v, .r = cl, .src = level ? v->mip[level - 1] : v->comp };
    j.sw = v->comp_w; j.sh = v->comp_h;
    for (int m = 0; m < level; m++) { j.sw = MAX(j.sw / 2, 1); j.sh = MAX(j.sh / 2, 1); }
    double k = 1.0 / (1 << level);
    j.zoom = v->zoom / k;
    j.ox = (v->ox + (cl.x - r.x) / v->zoom) * k; j.oy = (v->oy + (cl.y - r.y) / v->zoom) * k;
    j.xmap = malloc(sizeof(int) * (size_t)cl.w);
    j.px = ui_pixels(&j.pw);
    if (j.xmap && j.px) {
        for (int x = 0; x < cl.w; x++) { int sx = (int)floor(j.ox + (x + 0.5) / j.zoom); j.xmap[x] = sx < 0 || sx >= j.sw ? -1 : sx; }
        j.rows = MAX(cl.h / (cpu_count() * 2) + 1, 32);
        parallel_draw((cl.h + j.rows - 1) / j.rows, blit_rows, &j);
    }
    free(j.xmap);
}
static bool for_figure;                                    /* boxes around cells to check are notes for the one who corrects: not in a figure */
static i32 cells_under(Viewer *v, int mx, int my) {
    const Layer *cells = viewer_find(v, "DIC masks");
    return cells && cells->kind == LAYER_LABELS ? viewer_label_at(cells, 0, (int)floor(v->oy + (my - v->canvas.y) / v->zoom), (int)floor(v->ox + (mx - v->canvas.x) / v->zoom)) : 0;
}
/* a cell has one mark: when something is said of it together with another cell, that is the one */
static bool cells_mark_wanted(Viewer *v, const VPoint *p) {
    const Cell *c = p->other ? NULL : cell_find(cells_of_view(v), p->cell);
    const Mark *m = mark_of(p->text);
    return !c || !c->flag || !m || str_eq(c->flag, m->name);
}
/* Suggestions made without the bud model are kept as boxes and circles, and drawn as the line around the cell. */
static bool suggestion(Viewer *v, const Layer *l, const VShape *s) {
    if (s->kind == SHAPE_LINE || !mark_of(l->name)) return false;
    if (for_figure) return true;
    const Layer *cells = viewer_find(v, "DIC masks");
    i32 on = cells && cells->kind == LAYER_LABELS ? viewer_label_at(cells, 0, (int)((s->y0 + s->y1) / 2), (int)((s->x0 + s->x1) / 2)) : 0;
    return on && cells_mark(v, on, 0, s->edge, l->opacity);
}
static const char *draw_overlays(Viewer *v, Rect r, bool hover) {
    static const char *box_was;                              /* the box under the mouse in the last picture; only compared */
    const char *box = NULL;
    double box_size = 0;
    const char *tip = NULL;
    int mx = ui_mouse_x(), my = ui_mouse_y();
    double thin = MAX(1.5 * ui_scale, 1.0);
    for (int i = 0; i < v->layers.n; i++) {
        Layer *l = v->layers.v[i];
        if (!l->visible || l->opacity <= 0) continue;
        if (l->kind == LAYER_SHAPES) {
            for (int k = 0; k < l->shapes.n; k++) {
                VShape *s = &l->shapes.v[k];
                if (suggestion(v, l, s)) continue;
                if (for_figure && s->kind == SHAPE_BOX) continue;
                double x0 = sx_of(v, s->x0 + 0.5), y0 = sy_of(v, s->y0 + 0.5), x1 = sx_of(v, s->x1 + 0.5), y1 = sy_of(v, s->y1 + 0.5);
                if (MAX(x0, x1) < r.x - 50 || MIN(x0, x1) > r.x + r.w + 50 || MAX(y0, y1) < r.y - 50 || MIN(y0, y1) > r.y + r.h + 50) continue;
                double width = MAX(s->width * v->zoom, thin);
                double t = s->born ? ui_since(s->born + (k % 16) * 0.015, 0.45) : 1, g = ui_smooth(t);
                if (t <= 0) continue;
                Color edge = color_alpha(s->edge, l->opacity * g), face = color_alpha(s->face, l->opacity * g);
                if (s->kind == SHAPE_LINE) { x1 = x0 + (x1 - x0) * g; y1 = y0 + (y1 - y0) * g; }
                if (s->kind == SHAPE_LINE) draw_line(x0, y0, x1, y1, width, edge);
                else if (s->kind == SHAPE_ELLIPSE) draw_ellipse((x0 + x1) / 2, (y0 + y1) / 2, fabs(x1 - x0) / 2, fabs(y1 - y0) / 2, width, edge, face);
                else viewer_corners(MIN(x0, x1), MIN(y0, y1), MAX(x0, x1), MAX(y0, y1), edge, 0);
            }
        } else if (l->kind == LAYER_POINTS) {
            if (for_figure && l->symbol == SYM_SQUARE) continue;
            bool by_z = l->has_z && !v->max_proj && v->nz > 1, fresh = ui_since(l->born, 0.95) < 1;
            double strength = ring_strength(v, l);
            if (strength <= 0) continue;
            if (draw_stamped(v, l, by_z, fresh)) continue;
            for (int k = 0; k < l->points.n; k++) {
                VPoint *p = &l->points.v[k];
                double alpha = l->opacity * strength;
                if (by_z) {
                    double dz = fabs(p->z - v->z);
                    if (dz > l->z_range + 0.01) continue;
                    alpha *= 1 - 0.7 * dz / (l->z_range + 1);
                }
                double x = sx_of(v, p->x + 0.5), y = sy_of(v, p->y + 0.5);
                double half = p->size * v->zoom / 2;
                if (x + half < r.x - 20 || x - half > r.x + r.w + 20 || y + half < r.y - 20 || y - half > r.y + r.h + 20) continue;
                if (fresh) {
                    /* new spots pop up one after the other, in no particular order, each with a ring that runs out */
                    double t = (ui_time() - l->born - ((u32)k * 2654435761u >> 16) / 65536.0 * 0.6) / 0.3;
                    if (t <= 0) continue;
                    if (t < 1) {
                        if (l->symbol != SYM_TEXT) draw_ring(x, y, half + 9 * ui_scale * ui_smooth(t), MAX(1.2 * ui_scale, 1), color_alpha(p->color, alpha * 0.6 * (1 - t)));
                        half *= ui_spring(t); alpha *= ui_smooth(t);
                    }
                }
                Color c = color_alpha(p->color, alpha);
                bool inside = false;
                switch (l->symbol) {
                case SYM_SQUARE:
                    if (cells_mark_done(v, p)) break;
                    /* around the cells it is about; without them around the place where they were */
                    if (cells_mark_wanted(v, p) && !cells_mark(v, p->cell, p->other, p->color, alpha)) viewer_corners(x - half, y - half, x + half, y + half, c, 0);
                    if (p->ring) draw_ring(x, y, half, 2.1 * ui_scale, c);
                    /* beside a cell its card says it; while links are drawn there is no card */
                    if (v->tool == TOOL_LINE) { i32 on = cells_under(v, mx, my); inside = on && (on == p->cell || on == p->other); }
                    break;
                case SYM_TEXT:
                    if (p->text) {
                        Rect b;
                        if (!cells_phase(v, p->cell, p->text, alpha, &b)) b = viewer_phase(x, y, p->text, alpha);
                        inside = mx >= b.x - 2 && mx < b.x + b.w + 2 && my >= b.y - 2 && my < b.y + b.h + 2;
                    }
                    break;
                case SYM_CROSS: {
                    double h = MAX(half * 0.7, 3.5 * ui_scale);
                    Color dark = color_alpha(0xff000000, alpha * 0.4);          /* a dark edge keeps it visible on bright signal */
                    draw_line(x - h, y - h, x + h, y + h, thin + 1.2 * ui_scale, dark);
                    draw_line(x - h, y + h, x + h, y - h, thin + 1.2 * ui_scale, dark);
                    draw_line(x - h, y - h, x + h, y + h, thin, c);
                    draw_line(x - h, y + h, x + h, y - h, thin, c);
                    inside = hypot(mx - x, my - y) <= h + 1;
                    break;
                }
                case SYM_DOT: {
                    /* a small dot with a dark rim: reads on bright signal and stays out of the way */
                    double rad = dot_radius(half), full = p->size * v->zoom / 2;
                    draw_disc(x, y, rad + 0.8 * ui_scale, color_alpha(0xff000000, alpha * dot_strength(full) * dot_rim(full)));
                    draw_disc(x, y, rad, color_alpha(c, dot_strength(full)));
                    inside = hypot(mx - x, my - y) <= rad + 3;
                    break;
                }
                case SYM_DISC: case SYM_RING: default: {
                    double rad = l->symbol == SYM_RING ? MAX(half, 4.5 * ui_scale) : CLAMP(half, 4 * ui_scale, 11 * ui_scale);
                    double ring = l->symbol == SYM_RING ? MAX(thin, rad * 0.22) : MAX(1.3 * ui_scale, 1);
                    draw_ring(x, y, rad, ring + 1.4 * ui_scale, color_alpha(0xff000000, alpha * 0.3));
                    draw_ring(x, y, rad, ring, c);
                    inside = hypot(mx - x, my - y) <= rad + 1;
                }
                }
                if (hover && inside && p->tip) {
                    /* of boxes in each other the smallest is meant */
                    if (l->symbol == SYM_SQUARE) { if (!box || p->size < box_size) { box = p->tip; box_size = p->size; } }
                    else tip = p->tip;
                }
            }
        }
    }
    if (box != box_was) { box_was = box; ui_moving(); }
    return tip ? tip : box;                                  /* on a badge in a box: what the badge says */
}

/* The part of the canvas that shows the image, drawn again k times as large in px (w x h, black before), for figure.c. */
Rect viewer_image_part(const Viewer *v) {
    Rect c = v->canvas;
    int x0 = MAX((int)ceil(sx_of(v, 0)), c.x), y0 = MAX((int)ceil(sy_of(v, 0)), c.y);
    int x1 = MIN((int)floor(sx_of(v, v->w)), c.x + c.w), y1 = MIN((int)floor(sy_of(v, v->h)), c.y + c.h);
    return rect(x0, y0, MAX(x1 - x0, 0), MAX(y1 - y0, 0));
}
void viewer_draw_large(Viewer *v, u32 *px, Rect part, int k) {
    Rect was = v->canvas, r = rect(0, 0, part.w * k, part.h * k);
    double ox = v->ox, oy = v->oy, zoom = v->zoom, scale = ui_scale;
    v->ox += (part.x - was.x) / zoom; v->oy += (part.y - was.y) / zoom;
    v->zoom *= k; ui_scale *= k; v->canvas = r;
    draw_target(px, r.w, r.h);
    draw_picture(v, r, r);
    for_figure = true;
    draw_overlays(v, r, false);
    for_figure = false;
    cells_dim(v, r);
    cells_outline_chosen(v);
    v->ox = ox; v->oy = oy; v->zoom = zoom; v->canvas = was; ui_scale = scale;
}

static bool can_edit(const Viewer *v) {
    Layer *l = v->selected;
    return l && l->kind == LAYER_LABELS && l->editable && l->visible && !(v->max_proj && l->data.d > 1);     /* in 3D too: taking a tool goes back to the flat image */
}

/* ---- contrast remembered per layer name (so per channel), in <home>/.buddy-desktop/settings.json ---- */
static Json *settings;
static bool settings_dirty;
static double settings_changed_at;
static char *settings_path(void) {
    char *home = home_dir(), *dir = path_join(home, ".buddy-desktop"), *file = path_join(dir, "settings.json");
    make_dirs(dir);
    mem_free(home); mem_free(dir);
    return file;
}
static void settings_load(void) {
    Guard g;
    if (!settings) {
        if (TRY(&g)) {
            char *file = settings_path();
            if (file_exists(file)) settings = json_load(file);
            guard_ok(&g);
        }
        if (!settings || settings->type != J_DICT) settings = json_dict();
    }
}
Json *viewer_setting(const char *key) { settings_load(); return json_get(settings, key); }
void viewer_setting_set(const char *key, Json *value) {
    settings_load();
    json_set(settings, key, value);
    settings_dirty = true; settings_changed_at = now();
}
static Json *contrast_store(void) {
    settings_load();
    Json *c = json_get(settings, "contrast");
    if (!c || c->type != J_DICT) { json_set(settings, "contrast", json_dict()); c = json_get(settings, "contrast"); }
    return c;
}
void viewer_settings_save(void) {
    if (!settings_dirty) return;
    settings_dirty = false;
    Guard g;
    if (TRY(&g)) {
        char *file = settings_path(), *text = json_dump(settings, 1, false);
        file_write(file, text, strlen(text));
        guard_ok(&g);
    }
}
static void contrast_remember(Layer *l) {
    double v[2] = { l->lo, l->hi };
    Json *pair = json_list();
    json_push(pair, json_float(v[0])); json_push(pair, json_float(v[1]));
    /* with the automatic limits of this image: another image gets the same change from its own automatic limits, not
       these numbers (images differ in brightness, and a stack differs from its projection) */
    json_push(pair, json_float(l->auto_lo)); json_push(pair, json_float(l->auto_hi));
    json_set(contrast_store(), l->name, pair);
    settings_dirty = true; settings_changed_at = now();
}
static void contrast_forget(Layer *l) {
    Json *c = contrast_store();
    if (json_get(c, l->name)) { json_del(c, l->name); settings_dirty = true; settings_changed_at = now(); }
}
static void contrast_recall(Viewer *v) {
    for (int i = 0; i < v->layers.n; i++) {
        Layer *l = v->layers.v[i];
        if (l->recalled || l->kind != LAYER_IMAGE) continue;
        l->recalled = true;
        Json *pair = json_get(contrast_store(), l->name);
        if (!pair || pair->type != J_LIST || pair->n != 4) continue;           /* two numbers: an older version, which copied the limits */
        double lo = json_num(pair->v[0], l->lo), hi = json_num(pair->v[1], l->hi);
        double from_lo = json_num(pair->v[2], 0), from_hi = json_num(pair->v[3], 0);
        if (from_hi > from_lo && l->auto_hi > l->auto_lo) {
            double scale = (l->auto_hi - l->auto_lo) / (from_hi - from_lo);
            lo = l->auto_lo + (lo - from_lo) * scale;
            hi = l->auto_hi + (hi - from_hi) * scale;
        }
        if (!(hi > lo) || hi <= l->range_lo || lo >= l->range_hi) continue;      /* does not fit this image: automatic */
        l->lo = MAX(lo, l->range_lo); l->hi = MIN(hi, l->range_hi);
        l->by_hand = true;                                     /* limits somebody chose: the balance leaves the channel alone */
        viewer_changed(v);
    }
    if (settings_dirty && now() - settings_changed_at > 1) viewer_settings_save();
}

/* the drawn line under the mouse (screen pixels), -1 for none; part: 1 or 2 near that end, 0 along the line */
static int line_under(const Viewer *v, int mx, int my, int *part) {
    if (!v->lines) return -1;
    double reach = 7 * ui_scale, best = reach;
    int hit = -1;
    for (int k = v->lines->shapes.n - 1; k >= 0; k--) {
        const VShape *s = &v->lines->shapes.v[k];
        if (s->kind != SHAPE_LINE) continue;
        double x0 = sx_of(v, s->x0 + 0.5), y0 = sy_of(v, s->y0 + 0.5), x1 = sx_of(v, s->x1 + 0.5), y1 = sy_of(v, s->y1 + 0.5);
        double d0 = hypot(mx - x0, my - y0), d1 = hypot(mx - x1, my - y1), len2 = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
        double t = len2 > 0 ? CLAMP(((mx - x0) * (x1 - x0) + (my - y0) * (y1 - y0)) / len2, 0, 1) : 0;
        double d = hypot(mx - (x0 + t * (x1 - x0)), my - (y0 + t * (y1 - y0)));
        double ends = MIN(reach * 1.4, sqrt(len2) / 3);                /* a short line keeps a middle to move it by */
        int p = d0 <= ends && d0 <= d1 ? 1 : d1 <= ends ? 2 : 0;
        if (p) d = MIN(d0, d1) * 0.5;                                   /* an end wins over the body of another line */
        if (d < best) { best = d; hit = k; *part = p; }
    }
    return hit;
}
/* Mask layers that can be painted and the line layer stay: other parts of the program work on them. */
static bool can_remove(const Viewer *v, const Layer *l) { return l && !(l->kind == LAYER_LABELS && l->editable) && l != v->lines; }
/* When layers are shown, hidden or opened, the picture before goes over into the new one. The buffer of the window
   still holds the last frame when the canvas is drawn, so nothing has to be kept while nothing changes. */
static struct { u32 *px; Rect r; int cap; double since, zoom, ox, oy, turn; u32 shown; bool drawn, wipe, wiping; } G;
void viewer_wipe(void) { G.wipe = ui_motion; }
static u32 what_is_shown(const Viewer *v) {
    u32 k = 2166136261u;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (l->visible && (l->data.p || l->points.n)) k = (k ^ (u32)(uintptr_t)l ^ (u32)(l->born * 1000) ^ (u32)((uintptr_t)l->data.p >> 6 ^ (uintptr_t)l->points.v >> 4) ^ (u32)i) * 16777619u;
    }
    return (k ^ (u32)v->max_proj) * 16777619u ^ (u32)v->w * 31u ^ (u32)v->h;
}
static void ghost_catch(Viewer *v, Rect r) {
    u32 shown = what_is_shown(v);
    int pw;
    const u32 *px = ui_pixels(&pw);
    if (shown != G.shown && G.drawn && ui_motion && !viewer_no_fade && r.w == G.r.w && r.h == G.r.h && r.x == G.r.x && r.y == G.r.y && r.w > 0 && r.h > 0) {
        if (G.cap < r.w * r.h) { mem_free(G.px); G.cap = r.w * r.h; G.px = NEW_RAW(u32, G.cap); }
        for (int y = 0; y < r.h; y++) memcpy(G.px + (size_t)y * (size_t)r.w, px + (size_t)(r.y + y) * (size_t)pw + r.x, sizeof(u32) * (size_t)r.w);
        G.since = ui_time(); G.wiping = G.wipe; G.wipe = false;
    } else if (shown != G.shown || r.w != G.r.w || r.h != G.r.h || r.x != G.r.x) G.since = 0;
    G.shown = shown; G.r = r; G.drawn = true;
}
static void ghost_draw(const Viewer *v) {
    double t = ui_since(G.since, G.wiping ? 0.8 : 0.2);
    /* a view that moves in the meantime would leave the ghost behind: it goes at once */
    if (G.since == ui_time()) { G.zoom = v->zoom; G.ox = v->ox; G.oy = v->oy; G.turn = view3d_turn(); }
    if (t >= 1 || (v->w > 0 && (v->zoom != G.zoom || v->ox != G.ox || v->oy != G.oy || view3d_turn() != G.turn))) { G.since = 0; return; }
    int pw;
    u32 *px = ui_pixels(&pw);
    if (G.wiping) {                                         /* the new picture comes in behind a line of light */
        int at = (int)(ui_smooth(t) * G.r.w);
        for (int y = 0; y < G.r.h; y++) memcpy(px + (size_t)(G.r.y + y) * (size_t)pw + G.r.x + at, G.px + (size_t)y * (size_t)G.r.w + at, sizeof(u32) * (size_t)(G.r.w - at));
        for (int k = 0; k < S(26); k++) if (at - k >= 0 && at - k < G.r.w) { double f = 1 - (double)k / S(26); draw_rect(rect(G.r.x + at - k, G.r.y, 1, G.r.h), color_alpha(0xffcfe6ff, 0.55 * f * f)); }
        return;
    }
    u32 a = (u32)(256 * (1 - ui_smooth(t))), b = 256 - a;
    for (int y = 0; y < G.r.h; y++) {
        u32 *p = px + (size_t)(G.r.y + y) * (size_t)pw + G.r.x;
        const u32 *q = G.px + (size_t)y * (size_t)G.r.w;
        for (int x = 0; x < G.r.w; x++)
            p[x] = (((q[x] & 0xff00ff) * a + (p[x] & 0xff00ff) * b) >> 8 & 0xff00ff) | (((q[x] & 0x00ff00) * a + (p[x] & 0x00ff00) * b) >> 8 & 0x00ff00);
    }
}
void (*viewer_picked)(Viewer *v, Area a, bool click);
void (*viewer_clicked)(Viewer *v, i32 label);
bool (*viewer_empty)(Rect r);
void (*viewer_over)(Viewer *v, Rect r);
static Area area_between(const Viewer *v, double y0, double x0, double y1, double x1) {
    Area a = { CLAMP((int)floor(MIN(y0, y1)), 0, v->h), CLAMP((int)floor(MIN(x0, x1)), 0, v->w), CLAMP((int)ceil(MAX(y0, y1)), 0, v->h), CLAMP((int)ceil(MAX(x0, x1)), 0, v->w) };
    return a;
}
static double area_cross_x(const Viewer *v) { return CLAMP(sx_of(v, v->area.x1), v->canvas.x + 12 * ui_scale, v->canvas.x + v->canvas.w - 12 * ui_scale); }
static double area_cross_y(const Viewer *v) { return CLAMP(sy_of(v, v->area.y0), v->canvas.y + 12 * ui_scale, v->canvas.y + v->canvas.h - 12 * ui_scale); }
/* the image around it is darker; a cross at its corner takes it away */
static void area_draw(const Viewer *v, Area a, bool drag) {
    int x0 = (int)floor(sx_of(v, a.x0)), y0 = (int)floor(sy_of(v, a.y0)), x1 = (int)ceil(sx_of(v, a.x1)), y1 = (int)ceil(sy_of(v, a.y1));
    int l = (int)floor(sx_of(v, 0)), t = (int)floor(sy_of(v, 0)), r = (int)ceil(sx_of(v, v->w)), b = (int)ceil(sy_of(v, v->h));
    double k = ui_scale;
    Color dark = 0x80000000;
    draw_rect(rect(l, t, r - l, y0 - t), dark);
    draw_rect(rect(l, y1, r - l, b - y1), dark);
    draw_rect(rect(l, y0, x0 - l, y1 - y0), dark);
    draw_rect(rect(x1, y0, r - x1, y1 - y0), dark);
    draw_box(x0 - 0.5, y0 - 0.5, x1 + 0.5, y1 + 0.5, 1.5 * k, 0xffffffff);
    if (drag) {
        char size[40];
        snprintf(size, sizeof size, "%d x %d", a.x1 - a.x0, a.y1 - a.y0);
        viewer_text(x0 + S(5), y0 + S(4), size, 0xffffffff);
        return;
    }
    double cx = area_cross_x(v), cy = area_cross_y(v), d = 3.6 * k;
    bool on = hypot(ui_mouse_x() - cx, ui_mouse_y() - cy) <= 11 * k;
    draw_disc(cx, cy, 9 * k, on ? T.accent_hover : 0xffffffff);
    draw_line(cx - d, cy - d, cx + d, cy + d, 1.6 * k, on ? 0xffffffff : 0xff181b21);
    draw_line(cx - d, cy + d, cx + d, cy - d, 1.6 * k, on ? 0xffffffff : 0xff181b21);
}
bool viewer_no_fade;
void viewer_canvas(Viewer *v, Rect r) {
    ghost_catch(v, r);
    if (v->doomed) {
        Layer *gone = v->doomed;
        v->doomed = NULL;
        for (int i = 0; i < v->layers.n; i++) if (v->layers.v[i] == gone && can_remove(v, gone)) { viewer_remove(v, gone); break; }
    }
    contrast_recall(v);
    Id id = ui_id("viewer canvas");
    v->canvas = r;
    /* a view that still is as "fit" left it follows the size of the window */
    if (!v->fit && v->w > 0 && (r.w != v->fit_w || r.h != v->fit_h) && v->zoom == v->fit_zoom && v->ox == v->fit_ox && v->oy == v->fit_oy) v->fit = true;
    if (v->fit && r.w > 0 && r.h > 0 && v->w > 0) {
        v->want_zoom = v->zoom_t = 0;
        fit(v, r);
        v->fit = false;
        v->fit_w = r.w; v->fit_h = r.h; v->fit_zoom = v->zoom; v->fit_ox = v->ox; v->fit_oy = v->oy;
    }
    if (v->go_since && ((ui_hovered(r) && ui_wheel() != 0) || v->panning)) v->go_since = 0;      /* the hand on the mouse wins */
    go_glide(v);
    zoom_glide(v);
    if (v->three && v->area_wanted) view3d_leave(v, true);
    if (v->three && v->tool != TOOL_PAN) view3d_leave(v, true);     /* 3D is for looking: who takes a tool gets the flat image at once */
    if (view3d_canvas(v, r)) { ghost_draw(v); return; }
    Touch t = v->w > 0 ? ui_touch(id, r) : (Touch){0};       /* without an image the clicks are for the card in the middle */
    bool hover = ui_hovered(r);
    int mx = ui_mouse_x(), my = ui_mouse_y();
    double ix = v->ox + (mx - r.x) / v->zoom, iy = v->oy + (my - r.y) / v->zoom;      /* the mouse in pixels of the image */
    Layer *sel = v->selected;
    bool edit = can_edit(v);
    Tool tool = v->tool;
    if ((tool == TOOL_PAINT || tool == TOOL_ERASE || tool == TOOL_FILL || tool == TOOL_PICK) && !edit) tool = TOOL_PAN;
    if (tool == TOOL_LINE && !(v->lines && v->lines->visible)) tool = TOOL_PAN;

    /* zoom and pan */
    if (hover && ui_wheel() != 0) {
        if (ui_mods() & MOD_CTRL) v->z = CLAMP(v->z + (ui_wheel() > 0 ? 1 : -1), 0, v->nz - 1), viewer_changed(v);
        else zoom_by_wheel(v, pow(1.25, ui_wheel()), mx, my);
        ui_use_wheel();
        ui_refresh();
    }
    /* the area of Spot tuning: drawn like a selection anywhere, from corner to corner */
    if (!v->areas) v->area_wanted = v->area_drag = false;
    bool take_area = v->areas && v->w > 0 && (v->area_wanted || (ui_mods() & MOD_SHIFT));
    if (v->areas && v->area_on && t.pressed && hypot(mx - area_cross_x(v), my - area_cross_y(v)) <= 11 * ui_scale) { v->area_on = false; t.pressed = false; ui_refresh(); }
    else if (take_area && t.pressed) { v->area_drag = true; v->line_y = iy; v->line_x = ix; v->want_zoom = v->zoom_t = v->go_since = 0; t.pressed = false; }
    bool take_cells = !take_area && v->picking && v->w > 0 && !v->areas && (ui_mods() & MOD_SHIFT);
    if (take_cells && t.pressed) { v->pick_drag = true; v->line_y = iy; v->line_x = ix; v->press_x = mx; v->press_y = my; v->want_zoom = v->zoom_t = v->go_since = 0; t.pressed = false; }
    if (v->pick_drag && !ui_mouse_down(0)) {
        v->pick_drag = false;
        bool click = hypot(mx - v->press_x, my - v->press_y) < 4 * ui_scale;
        if (viewer_picked) viewer_picked(v, click ? (Area){ (int)floor(iy), (int)floor(ix), 0, 0 } : area_between(v, v->line_y, v->line_x, iy, ix), click);
        ui_refresh();
    }
    if (v->area_drag && !ui_mouse_down(0)) {
        Area a = area_between(v, v->line_y, v->line_x, iy, ix);
        v->area_drag = false;
        if (a.y1 - a.y0 >= 8 && a.x1 - a.x0 >= 8) { v->area = a; v->area_on = v->area_new = true; v->area_wanted = false; }
        ui_refresh();
    }
    bool pan_button = (hover && !ui_is_active(id) && (ui_mouse_pressed(1) || ui_mouse_pressed(2))) || (t.pressed && tool == TOOL_PAN);
    if (pan_button && !v->stroke && !v->lining) { v->panning = true; v->pan_x = v->press_x = mx; v->pan_y = v->press_y = my; v->want_zoom = v->zoom_t = v->go_since = 0; ui_set_active(id); }
    if (v->panning) {
        if (!ui_mouse_down(0) && !ui_mouse_down(1) && !ui_mouse_down(2)) {
            v->panning = false;
            /* a click that did not move the image chooses the cell under it */
            if (tool == TOOL_PAN && hover && hypot(mx - v->press_x, my - v->press_y) < 3 * ui_scale) {
                Layer *cells = viewer_find(v, "DIC masks");
                i32 label = cells && cells->kind == LAYER_LABELS && cells->visible ? viewer_label_at(cells, 0, (int)floor(iy), (int)floor(ix)) : 0;
                cells_choose(v, label, false);
                if (viewer_clicked) viewer_clicked(v, label);
            }
        }
        else {
            v->ox -= (mx - v->pan_x) / v->zoom; v->oy -= (my - v->pan_y) / v->zoom;
            v->pan_x = mx; v->pan_y = my;
        }
    } else if (t.pressed && (tool == TOOL_PAINT || tool == TOOL_ERASE)) {
        stroke_begin(v, sel);
        paint_disc(v, sel, iy, ix, tool == TOOL_ERASE ? 0 : sel->selected);
        v->last_y = iy; v->last_x = ix;
    } else if (v->stroke && t.held) {
        if (iy != v->last_y || ix != v->last_x) paint_line(v, sel, v->last_y, v->last_x, iy, ix, v->tool == TOOL_ERASE ? 0 : sel->selected);
        v->last_y = iy; v->last_x = ix;
    } else if (t.pressed && tool == TOOL_FILL) {
        stroke_begin(v, sel);
        flood(v, sel, (int)floor(iy), (int)floor(ix), sel->selected);
        stroke_end(v, sel);
    } else if (t.pressed && tool == TOOL_PICK) {
        i32 value = viewer_label_at(sel, v->z, (int)floor(iy), (int)floor(ix));
        if (value) sel->selected = value;
    } else if (t.pressed && tool == TOOL_LINE) {
        /* on a line that is there: drag an end to change it, the middle to move it; elsewhere a new line starts */
        int part = 0, hit = line_under(v, mx, my, &part);
        if (hit >= 0) { v->grab = hit; v->grab_part = part; v->grab_from = v->lines->shapes.v[hit]; v->grab_y = iy; v->grab_x = ix; }
        else { v->lining = true; v->line_y = iy; v->line_x = ix; }
    }
    if (v->grab >= 0 && !(v->lines && v->grab < v->lines->shapes.n)) v->grab = -1;
    if (v->grab >= 0) {
        VShape *sh = &v->lines->shapes.v[v->grab], was = v->grab_from;
        float dy = (float)(iy - v->grab_y), dx = (float)(ix - v->grab_x);
        *sh = was;
        if (v->grab_part != 2) { sh->y0 = was.y0 + dy; sh->x0 = was.x0 + dx; }
        if (v->grab_part != 1) { sh->y1 = was.y1 + dy; sh->x1 = was.x1 + dx; }
        if (!ui_mouse_down(0)) {
            if (hypot(sh->y1 - sh->y0, sh->x1 - sh->x0) < 1.5) *sh = was;          /* ends pulled together: left as it was */
            else if (dy != 0 || dx != 0) {
                Change c = { CHANGE_LINE_MOVE, v->lines, 0, v->grab, NULL, NULL, NULL, *sh, was };
                record(v, c);
            }
            v->grab = -1;
        }
        ui_refresh();
    }
    if (v->stroke && !ui_mouse_down(0)) stroke_end(v, sel);
    if (v->lining && !ui_mouse_down(0)) {
        v->lining = false;
        if (v->lines && hypot(iy - v->line_y, ix - v->line_x) >= 1.5) {
            Change c = { CHANGE_LINE, v->lines, 0, 0, NULL, NULL, NULL, { SHAPE_LINE, (float)(v->line_y - 0.5), (float)(v->line_x - 0.5), (float)(iy - 0.5), (float)(ix - 0.5), 0xffffff00, 0, 4, 0 }, {0} };
            PUSH(v->lines->shapes, c.shape);
            record(v, c);
        }
    }

    /* the picture */
    clip_push(r);
    Rect cl = clip_now();
    if (v->w > 0 && v->h > 0 && cl.w > 0 && cl.h > 0) {
        draw_picture(v, r, cl);
        /* a thin frame around the image, so its edge shows on the black canvas */
        draw_box(floor(sx_of(v, 0)) - 0.5, floor(sy_of(v, 0)) - 0.5, ceil(sx_of(v, v->w)) + 0.5, ceil(sy_of(v, v->h)) + 0.5, 1, 0xff30333a);
    } else if (viewer_empty && viewer_empty(r)) {
        /* the live view of the pipeline (live.c) */
    } else {
        draw_rect(r, T.canvas);
        /* the empty canvas says what to do next */
        int cw = MIN(r.w - S(40), S(520)), ch = S(192);
        Rect card = rect(r.x + (r.w - cw) / 2, r.y + (r.h - ch) / 2, cw, ch);
        draw_round(card, S(10), T.panel);
        draw_round_frame(card, S(10), 1, T.border);
        draw_text_in(rect(card.x, card.y + S(22), card.w, S(30)), "No image open", FONT_BIG, T.text, ALIGN_CENTER);
        draw_text_in(rect(card.x, card.y + S(62), card.w, S(20)), "Drop a microscope image (.vsi, .tif), a config file or an image folder here,", FONT_NORMAL, T.text_dim, ALIGN_CENTER);
        draw_text_in(rect(card.x, card.y + S(84), card.w, S(20)), "or start on the right: 1 choose a config, 2 run the steps, 3 correct the images.", FONT_NORMAL, T.text_dim, ALIGN_CENTER);
        static const char animation[] = "play the animation when buddy starts";
        bool on = json_true(viewer_setting("start_animation"), true);
        int aw = text_width(animation, FONT_NORMAL) + S(28);
        if (ui_check(rect(card.x + (card.w - aw) / 2, card.y + S(122), aw, S(24)), animation, &on, 0)) viewer_setting_set("start_animation", json_bool(on));
        static const char movement[] = "movement in the window";
        aw = text_width(movement, FONT_NORMAL) + S(28);
        Rect mr = rect(card.x + (card.w - aw) / 2, card.y + S(148), aw, S(24));
        bool moves = ui_motion;
        if (ui_check(mr, movement, &moves, 0)) { ui_motion = moves; viewer_setting_set("movement", json_bool(moves)); }
        ui_tooltip(mr, "Buttons, lists and zooming glide, and results appear one after the other. Off: everything is there at once.");
    }
    const char *tip = draw_overlays(v, r, hover && !v->stroke && !v->panning);
    if (viewer_over && v->w > 0) { clip_push(r); viewer_over(v, r); clip_pop(); }
    if (v->areas && v->w > 0 && (v->area_drag || v->area_on)) area_draw(v, v->area_drag ? area_between(v, v->line_y, v->line_x, iy, ix) : v->area, v->area_drag);
    if (v->pick_drag && hypot(mx - v->press_x, my - v->press_y) >= 4 * ui_scale) {
        draw_rect(rect((int)MIN(v->press_x, mx), (int)MIN(v->press_y, my), (int)fabs(mx - v->press_x), (int)fabs(my - v->press_y)), 0x24ffffff);
        draw_box(MIN(v->press_x, mx), MIN(v->press_y, my), MAX(v->press_x, mx), MAX(v->press_y, my), 1.4 * ui_scale, 0xffffffff);
    }
    cells_canvas(v, r, hover && !v->area_drag && !v->pick_drag && !v->stroke && !v->panning && !v->lining && v->grab < 0, !tip, (i32)floor(iy), (i32)floor(ix));
    ghost_draw(v);
    if (v->lining) draw_line(sx_of(v, v->line_x), sy_of(v, v->line_y), mx, my, MAX(4 * v->zoom, 2 * ui_scale), 0xffffff00);
    if (tool == TOOL_LINE && !v->lining && !v->panning && (hover || v->grab >= 0)) {
        /* what a press would take hold of: rings on the ends of the line under the mouse, the taken end filled in */
        int part = v->grab_part, hit = v->grab >= 0 ? v->grab : line_under(v, mx, my, &part);
        if (hit >= 0 && hit < v->lines->shapes.n) {
            const VShape *s = &v->lines->shapes.v[hit];
            double ex[2] = { sx_of(v, s->x0 + 0.5), sx_of(v, s->x1 + 0.5) }, ey[2] = { sy_of(v, s->y0 + 0.5), sy_of(v, s->y1 + 0.5) };
            for (int e = 0; e < 2; e++) draw_ring(ex[e], ey[e], 6 * ui_scale, MAX(part == 0 || part == e + 1 ? 2.5 * ui_scale : ui_scale, 1), 0xffffffff);
        }
    }
    if (hover && !v->panning && (tool == TOOL_PAINT || tool == TOOL_ERASE)) {
        double rad = MAX(sel->brush, 1) / 2.0 * v->zoom;
        draw_ring(mx, my, rad, MAX(ui_scale, 1), 0xffffffff);
        draw_ring(mx, my, rad + MAX(ui_scale, 1), MAX(ui_scale, 1), 0x80000000);
    }
    clip_pop();
    if (hover) ui_cursor(v->panning ? CUR_MOVE : tool == TOOL_PAN && !take_area && !v->area_drag && !take_cells && !v->pick_drag ? CUR_ARROW : CUR_CROSS);
    if (tip && hover) ui_tooltip_now(tip);

    /* what is under the mouse */
    v->status[0] = 0;
    int px = (int)floor(ix), py = (int)floor(iy);
    if (hover && v->w > 0 && px >= 0 && py >= 0 && px < v->w && py < v->h) {
        Buf b = {0};
        if (v->nz > 1 && !v->max_proj) buf_fmt(&b, "z %d  ", v->z);
        buf_fmt(&b, "y %d  x %d", py, px);
        for (int i = v->layers.n - 1; i >= 0; i--) {
            Layer *l = v->layers.v[i];
            if (!l->visible || !l->data.p || px >= l->data.w || py >= l->data.h) continue;
            if (l->kind == LAYER_LABELS) {
                i32 value = l->data.d > 1 && v->max_proj ? 0 : viewer_label_at(l, v->z, py, px);
                if (value) buf_fmt(&b, "   %s: %d%s", l->name, value, l->colors == COLORS_BUDS ? (value == 1 ? " (bud)" : value == 3 ? " (mother)" : "") : "");
            } else if (l->kind == LAYER_IMAGE) {
                Arr plane = { l->data.type, 1, l->data.h, l->data.w, (void *)shown_plane(v, l) };
                double value = arr_get(plane, (size_t)py * (size_t)l->data.w + (size_t)px);
                if (l->data.type == F32) buf_fmt(&b, "   %s: %.4g", l->name, value); else buf_fmt(&b, "   %s: %.0f", l->name, value);
            }
            if (b.n > sizeof v->status - 60) break;
        }
        snprintf(v->status, sizeof v->status, "%s", b.v);
        mem_free(b.v);
    }
}

void viewer_dims(Viewer *v, Rect r) {
    bool stack = v->nz > 1;
    view3d_button(v, cut_right(&r, S(46)));
    cut_right(&r, S(6));
    figure_button(v, cut_right(&r, S(62)));
    cut_right(&r, S(10));
    if (v->three) { view3d_controls(v, r); return; }
    if (r.w > S(330) && cells_to_check(v)) { cells_check_button(v, cut_right(&r, S(128))); cut_right(&r, S(10)); }
    Rect box = cut_right(&r, S(138));
    /* the box changes at once. An image of the pipeline is opened as projections (fast); its stacks are read in the
       background when they are wanted, and from then on both are there */
    bool coming = v->projections && v->want_stacks && !stack, mp = v->projections ? !v->want_stacks : v->max_proj;
    if (ui_check(box, "max projection", &mp, stack || v->projections ? 0 : UI_DISABLED)) {
        v->max_proj = mp; v->want_stacks = v->projections && !mp;
        viewer_changed(v);
    }
    ui_tooltip(box, v->projections ? "Ticked: the brightest value of all planes (fast). Untick to read the z-stacks and move through the planes."
                                   : "Show the brightest value of all planes of the stack (and the spots of all planes)");
    cut_right(&r, S(8));
    char t[48];
    snprintf(t, sizeof t, stack ? "%d / %d" : coming ? "reading\xe2\x80\xa6" : "-", v->z, v->nz - 1);
    Rect num = cut_right(&r, S(64));
    draw_text_in(num, t, FONT_NORMAL, stack && !v->max_proj ? T.text : T.text_off, ALIGN_RIGHT);
    ui_label(cut_left(&r, S(18)), "z", stack && !v->max_proj ? T.text_dim : T.text_off);
    double z = v->z;
    if (ui_slider(r, "z slider", &z, 0, MAX(v->nz - 1, 1), stack && !v->max_proj ? 0 : UI_DISABLED)) {
        int nz = (int)(z + 0.5);
        if (nz != v->z) { v->z = nz; viewer_changed(v); }
    }
}

static void kind_icon(Rect r, const Layer *l) {
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2, s = S(7);
    if (l->kind == LAYER_IMAGE) draw_round(rect(cx - s, cy - s, 2 * s, 2 * s), S(2), color_mix(0xff000000, cmap_colors[l->cmap], 0.85));
    else if (l->kind == LAYER_LABELS) {
        Color a = l->colors == COLORS_BUDS ? 0xffff4040 : 0xff58c7f3, b = l->colors == COLORS_BUDS ? 0xffd0d0d0 : 0xfff2a654;
        draw_disc(cx - s * 0.35, cy - s * 0.2, s * 0.72, a);
        draw_disc(cx + s * 0.45, cy + s * 0.35, s * 0.55, b);
    } else if (l->kind == LAYER_POINTS) {
        Color c = l->points.n ? l->points.v[0].color : 0xffffffff;
        if (l->symbol == SYM_SQUARE) { draw_ring(cx, cy, s * 0.62, 4 * ui_scale, color_alpha(CHECK_COLOR, 0.3)); draw_ring(cx, cy, s * 0.62, 1.8 * ui_scale, CHECK_COLOR); }
        else if (l->symbol == SYM_TEXT) viewer_phase(cx, cy, "S", 1);
        else if (l->symbol == SYM_DOT) draw_disc(cx, cy, s * 0.38, c);
        else draw_ring(cx, cy, s * 0.7, 1.5 * ui_scale, c);
    } else {
        Color c = l->shapes.n ? l->shapes.v[0].edge : 0xffffff00;
        draw_line(cx - s, cy + s * 0.6, cx + s, cy - s * 0.6, 1.8 * ui_scale, c);
        draw_disc(cx + s, cy - s * 0.6, 2 * ui_scale, c);
    }
}

/* The layer list, in groups per kind of layer; a group folds away with a click on its title and its box shows or hides
   all its layers. Within a group the top layer comes first, as napari shows them. */
static const struct { const char *title, *a, *b; } LIST_GROUPS[] = {
    { "Masks and buds", "masks", "cellcycle" }, { "Spots", "spots", NULL }, { "Filtered channels", "filtered", NULL },
    { "Raw channels", "raw", NULL }, { "Images", "images", NULL }, { "Other", NULL, NULL } };
bool (*viewer_group_shown)(int list_group);
void (*viewer_group_show)(int list_group, bool on);
bool (*viewer_channel_shown)(const char *channel);
void (*viewer_channel_show)(const char *channel, bool on);
static bool list_folded[COUNT(LIST_GROUPS)] = { false, false, false, true, false, false };
/* a spot channel (raw, filtered, spots) has one row of its own, which folds out to its layers */
typedef struct { char name[48]; bool open; } ListChannel;
static ListChannel list_channels[24];
static int list_channel_count;
static int list_channel(const Layer *l) {
    if (!*l->channel || (str_eq(l->channel, "DAPI") && !str_eq(l->group, "raw") && !str_eq(l->group, "filtered")) || (l->kind != LAYER_IMAGE && l->kind != LAYER_POINTS && !(l->kind == LAYER_LABELS && str_eq(l->group, "spots")))) return -1;
    for (int i = 0; i < list_channel_count; i++) if (str_eq(list_channels[i].name, l->channel)) return i;
    if (list_channel_count == COUNT(list_channels)) return -1;
    snprintf(list_channels[list_channel_count].name, sizeof list_channels[0].name, "%s", l->channel);
    return list_channel_count++;
}
static int list_group(const Layer *l) {
    if (list_channel(l) >= 0) return -1;
    for (int g = 0; g < COUNT(LIST_GROUPS) - 1; g++)
        if (str_eq(l->group, LIST_GROUPS[g].a) || (LIST_GROUPS[g].b && str_eq(l->group, LIST_GROUPS[g].b))) return g;
    return COUNT(LIST_GROUPS) - 1;
}
static void layer_row(Viewer *v, Rect *col, int i, int indent) {
    Layer *l = v->layers.v[i];
    Rect row = cut_top(col, S(26));
    ui_push_id("layer", i);
    Rect eye = rect(row.x + S(4) + indent, row.y, S(22), row.h);
    Rect rest = rect(row.x + S(26) + indent, row.y, row.w - S(26) - indent, row.h);
    if (ui_selectable(rest, "select", l == v->selected)) viewer_select(v, l);
    double on = ui_ease(ui_id("lead"), l == v->selected, 0.16), fresh = 1 - ui_smooth(ui_since(l->lit, 1.4));
    if (on > 0) draw_rect(rect(row.x, row.y, S(26) + indent, row.h), color_alpha(T.select, on));
    if (fresh > 0) draw_rect(row, color_alpha(T.accent, 0.45 * fresh));                 /* a new layer: seen at once in a long list */
    bool vis = l->visible;
    if (ui_check(eye, "##visible", &vis, 0)) { l->visible = vis; l->wanted = -1; viewer_changed(v); }
    ui_pop_id();
    Rect icon = cut_left(&rest, S(24));
    kind_icon(icon, l);
    cut_left(&rest, S(4));
    draw_text_in(rest, l->name, FONT_NORMAL, l->visible ? T.text : T.text_off, ALIGN_LEFT);
    char *about = ui_hovered(rest) ? marks_about(v, l) : NULL;
    if (about || text_width(l->name, FONT_NORMAL) > rest.w) ui_tooltip(rest, about ? about : l->name);
    mem_free(about);
}
/* a small arrow: down when open, right when folded */
void viewer_fold_arrow(double x, double y, Id id, bool folded) {
    double k = 3.5 * ui_scale, turn = -1.5707963 * ui_ease(id, folded, 0.16), co = cos(turn), si = sin(turn);
    double px[3] = { -k, 0, k }, py[3] = { -k / 2, k / 2, -k / 2 }, qx[3], qy[3];
    for (int i = 0; i < 3; i++) { qx[i] = x + px[i] * co - py[i] * si; qy[i] = y + px[i] * si + py[i] * co; }
    for (int i = 0; i < 2; i++) draw_line(qx[i], qy[i], qx[i + 1], qy[i + 1], 1.5 * ui_scale, T.text_dim);
}
static void thousands(char *out, int cap, int n) {
    if (n >= 1000) snprintf(out, (size_t)cap, "%d,%03d", n / 1000, n % 1000); else snprintf(out, (size_t)cap, "%d", n);
}
/* one channel: shown or not, its colour, its name, its number of spots; a click folds its layers out below it */
static void channel_row(Viewer *v, Rect *col, int c) {
    ListChannel *lc = &list_channels[c];
    int count = 0, shown = 0, spots = -1;
    double lit = 0;
    const Layer *image = NULL;
    bool dots = false;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (list_channel(l) != c) continue;
        count++; shown += l->visible;
        lit = MAX(lit, l->lit);
        if (l->kind == LAYER_IMAGE && (!image || l->visible)) image = l;
        /* the single spots, not the clusters they were found in */
        if (l->kind == LAYER_POINTS && l->symbol != SYM_CROSS && (!dots || l->symbol == SYM_DOT)) { spots = l->points.n; dots |= l->symbol == SYM_DOT; }
    }
    if (!count) return;
    Rect head = cut_top(col, S(28));
    ui_push_id("list channel", c);
    Rect box = rect(head.x + S(4), head.y, S(22), head.h), title = rect(head.x + S(26), head.y, head.w - S(26), head.h);
    draw_round(rect(head.x, head.y + S(1), head.w, head.h - S(2)), S(3), T.panel_alt);
    double fresh = 1 - ui_smooth(ui_since(lit, 1.4));
    if (fresh > 0) draw_round(rect(head.x, head.y + S(1), head.w, head.h - S(2)), S(3), color_alpha(T.accent, 0.45 * fresh));
    bool on = shown > 0 && (!viewer_channel_shown || viewer_channel_shown(lc->name));
    if (ui_check(box, "##channel visible", &on, 0)) {
        if (viewer_channel_show) viewer_channel_show(lc->name, on);
        int left = 0;
        for (int i = 0; i < v->layers.n; i++) if (list_channel(v->layers.v[i]) == c) {
            Layer *l = v->layers.v[i];
            if (!viewer_channel_show) { l->visible = on; l->wanted = -1; }
            left += l->visible;
        }
        /* ticked while each of its layers was hidden by itself: the one on top comes back */
        for (int i = v->layers.n - 1; on && !left && i >= 0; i--) if (list_channel(v->layers.v[i]) == c) { v->layers.v[i]->visible = true; v->layers.v[i]->wanted = -1; left = 1; }
        viewer_changed(v);
    }
    ui_tooltip(box, "Show or hide everything of this channel. Off stays off for the next images.");
    if (ui_selectable(title, "fold", false)) lc->open = !lc->open;
    viewer_fold_arrow(title.x + S(8), title.y + title.h / 2.0, ui_id("arrow"), !lc->open);
    ui_pop_id();
    Color tint = image ? cmap_colors[image->cmap] : 0xffffffff;
    draw_disc(title.x + S(26), title.y + title.h / 2.0, 5 * ui_scale, color_alpha(color_mix(0xff000000, tint, 0.9), on ? 1 : 0.35));
    char t[48] = "", n[24];
    if (spots >= 0) { thousands(n, sizeof n, spots); snprintf(t, sizeof t, "%s spot%s", n, spots == 1 ? "" : "s"); }
    else if (count > 1) snprintf(t, sizeof t, "%d of %d", shown, count);
    int tw = text_width(t, FONT_SMALL);
    draw_text_in(rect(title.x, title.y, title.w - S(8), title.h), t, FONT_SMALL, T.text_off, ALIGN_RIGHT);
    draw_text_in(rect(title.x + S(38), title.y, title.w - S(38) - tw - S(14), title.h), lc->name, FONT_NORMAL | FONT_BOLD, on ? T.text : T.text_off, ALIGN_LEFT);
    /* the selected layer stays in sight even when its channel is folded */
    for (int i = v->layers.n - 1; i >= 0; i--) if (list_channel(v->layers.v[i]) == c && (lc->open || v->layers.v[i] == v->selected)) layer_row(v, col, i, S(12));
    cut_top(col, S(2));
}
void viewer_layer_list(Viewer *v, Rect r) {
    draw_round(r, S(4), T.field);
    Rect col = ui_scroll_begin("layer list", rect_inset(r, S(3)));
    if (!v->layers.n) draw_text_in(cut_top(&col, S(36)), "  no layers", FONT_NORMAL, T.text_off, ALIGN_LEFT);
    int count[COUNT(LIST_GROUPS)] = {0}, shown[COUNT(LIST_GROUPS)] = {0}, groups = 0;
    bool channel[COUNT(list_channels)] = {0};
    for (int i = 0; i < v->layers.n; i++) {
        int g = list_group(v->layers.v[i]);
        if (g < 0) { channel[list_channel(v->layers.v[i])] = true; continue; }
        if (!count[g]++) groups++;
        shown[g] += v->layers.v[i]->visible;
    }
    for (int c = 0; c < list_channel_count; c++) groups += channel[c];
    for (int g = 0; g < COUNT(LIST_GROUPS); g++) {
        if (g == 1) {                                          /* the channels come after the masks, the top one first as in the picture */
            bool done[COUNT(list_channels)] = {0};
            for (int i = v->layers.n - 1; i >= 0; i--) {
                int c = list_channel(v->layers.v[i]);
                if (c >= 0 && !done[c]) { done[c] = true; channel_row(v, &col, c); }
            }
        }
        if (!count[g]) continue;
        if (groups > 1) {
            Rect head = cut_top(&col, S(26));
            draw_round(rect(head.x, head.y + S(2), head.w, head.h - S(3)), S(3), T.panel_alt);
            ui_push_id("layer group", g);
            Rect box = rect(head.x + S(4), head.y, S(22), head.h), title = rect(head.x + S(26), head.y, head.w - S(26), head.h);
            bool all = shown[g] > 0 && (!viewer_group_shown || viewer_group_shown(g));
            if (ui_check(box, "##group visible", &all, 0)) {
                if (viewer_group_show) viewer_group_show(g, all);
                /* ticking shows every layer of the group, also those that were hidden one by one */
                for (int i = 0; i < v->layers.n; i++) if (list_group(v->layers.v[i]) == g && (all || !viewer_group_show)) { v->layers.v[i]->visible = all; v->layers.v[i]->wanted = -1; }
                viewer_changed(v);
            }
            ui_tooltip(box, "Show or hide all layers of this group");
            if (ui_selectable(title, "fold", false)) list_folded[g] = !list_folded[g];
            ui_pop_id();
            viewer_fold_arrow(title.x + S(8), title.y + title.h / 2.0, ui_id(LIST_GROUPS[g].title), list_folded[g]);
            draw_text_in(rect(title.x + S(20), title.y, title.w - S(60), title.h), LIST_GROUPS[g].title, FONT_SMALL | FONT_BOLD, T.text_dim, ALIGN_LEFT);
            char n[24];
            snprintf(n, sizeof n, shown[g] == count[g] ? "%d" : "%d of %d", shown[g], count[g]);
            draw_text_in(rect(title.x, title.y, title.w - S(8), title.h), n, FONT_SMALL, T.text_off, ALIGN_RIGHT);
            if (list_folded[g]) {
                /* the selected layer stays in sight even in a folded group */
                for (int i = v->layers.n - 1; i >= 0; i--) if (v->layers.v[i] == v->selected && list_group(v->layers.v[i]) == g) layer_row(v, &col, i, S(6));
                continue;
            }
        }
        for (int i = v->layers.n - 1; i >= 0; i--) if (list_group(v->layers.v[i]) == g) layer_row(v, &col, i, groups > 1 ? S(6) : 0);
        if (groups > 1) cut_top(&col, S(3));
    }
    ui_scroll_end(col);
}

static bool tool_button(Viewer *v, Rect r, const char *label, Tool tool, bool enabled, const char *tip) {
    bool clicked = ui_button(r, label, (v->tool == tool ? UI_ON : 0) | (enabled ? 0 : UI_DISABLED));
    ui_tooltip(r, tip);
    if (clicked) { v->tool = tool; ui_refresh(); }
    return clicked;
}

void viewer_layer_controls(Viewer *v, Rect *col) {
    Layer *l = v->selected;
    if (!l) { ui_wrap(col, "Select a layer in the list below to change how it is shown.", T.text_off); return; }
    int lw = S(74);
    Rect row = cut_top(col, S(22));
    Rect rm = cut_right(&row, S(64));
    if (ui_button(rm, "remove", can_remove(v, l) ? 0 : UI_DISABLED)) { v->doomed = l; ui_refresh(); }
    ui_tooltip(rm, can_remove(v, l) ? "Take this layer out of the view (Delete key). No file is deleted; open the image again to get it back."
                                    : "Mask layers that can be corrected stay in the view: hide them with their check box.");
    draw_text_in(row, l->name, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
    cut_top(col, S(4));
    row = cut_top(col, ROW);
    ui_label(cut_left(&row, lw), "opacity", T.text_dim);
    if (ui_slider(row, "opacity", &l->opacity, 0, 1, 0)) { l->by_hand = true; viewer_changed(v); }
    if (l->kind == LAYER_IMAGE && l->cmap == 0 && !l->by_hand)
        ui_tooltip(row, "A gray picture is dimmed by itself while coloured channels are shown on it. Move the slider to set it yourself.");
    cut_top(col, S(4));
    if (l->kind == LAYER_IMAGE) {
        row = cut_top(col, ROW);
        ui_label(cut_left(&row, lw), "contrast", T.text_dim);
        if (ui_range(row, "contrast", &l->lo, &l->hi, l->range_lo, l->range_hi, 0)) { l->by_hand = true; contrast_remember(l); viewer_changed(v); }
        cut_top(col, S(4));
        row = cut_top(col, ROW);
        cut_left(&row, lw);
        int dec = l->data.type == F32 && l->range_hi - l->range_lo < 100 ? 3 : 0;
        int half = (row.w - S(4)) / 2;
        if (ui_number(cut_left(&row, half), "contrast low", &l->lo, l->range_lo, l->hi, 0, dec, 0)) { l->by_hand = true; contrast_remember(l); viewer_changed(v); }
        cut_left(&row, S(4));
        if (ui_number(row, "contrast high", &l->hi, l->lo, l->range_hi, 0, dec, 0)) { l->by_hand = true; contrast_remember(l); viewer_changed(v); }
        cut_top(col, S(4));
        row = cut_top(col, ROW);
        cut_left(&row, lw);
        Rect b = cut_left(&row, half);
        if (ui_button(b, "auto", 0)) { l->lo = l->auto_lo; l->hi = l->auto_hi; l->opacity = 1; l->by_hand = false; contrast_forget(l); viewer_changed(v); }
        ui_tooltip(b, "Back to automatic for this channel: its contrast limits, full opacity and its place in the balance of the shown channels. Also forgets the limits remembered for it");
        cut_left(&row, S(4));
        if (ui_button(row, "full", 0)) { l->lo = l->range_lo; l->hi = l->range_hi; l->by_hand = true; contrast_remember(l); viewer_changed(v); }
        ui_tooltip(row, "The whole range of the data");
        cut_top(col, S(4));
        row = cut_top(col, ROW);
        ui_label(cut_left(&row, lw), "colour", T.text_dim);
        int half2 = (row.w - GAP) / 2;
        if (ui_combo(cut_left(&row, half2), "colormap", viewer_colormaps, viewer_colormap_count, &l->cmap, 0)) { l->by_hand = true; viewer_changed(v); }
        cut_left(&row, GAP);
        static const char *const blends[] = { "additive", "translucent" };
        int blend = l->blend;
        if (ui_combo(row, "blending", blends, 2, &blend, 0)) { l->blend = (Blend)blend; l->by_hand = true; viewer_changed(v); }
        cut_top(col, S(4));
        row = cut_top(col, ROW);
        cut_left(&row, lw);
        int by_hand = 0;
        for (int i = 0; i < v->layers.n; i++) by_hand += v->layers.v[i]->kind == LAYER_IMAGE && v->layers.v[i]->by_hand;
        if (ui_button(row, "all channels automatic", by_hand ? 0 : UI_DISABLED)) {
            for (int i = 0; i < v->layers.n; i++) {
                Layer *o = v->layers.v[i];
                if (o->kind != LAYER_IMAGE || !o->by_hand) continue;
                if (o->auto_hi > o->auto_lo) { o->lo = o->auto_lo; o->hi = o->auto_hi; }
                o->opacity = 1; o->by_hand = false;
                contrast_forget(o);
            }
            viewer_changed(v);
        }
        ui_tooltip(row, by_hand ? "Every channel set by hand goes back to automatic contrast, full opacity and the automatic balance. Colours stay as chosen."
                                : "Nothing is set by hand: the shown channels are balanced automatically. A channel you change yourself is left exactly as you set it.");

    } else if (l->kind == LAYER_LABELS) {
        row = cut_top(col, ROW);
        cut_left(&row, lw);
        if (ui_check(row, "outlines only", &l->contour, 0)) viewer_changed(v);
        if (l->editable) {
            bool ok = can_edit(v);
            cut_top(col, S(4));
            row = cut_top(col, ROW);
            int bw = (row.w - 4 * S(4)) / 5;
            tool_button(v, cut_left(&row, bw), "move", TOOL_PAN, true, "Move the image by dragging (key 6).\nThe right mouse button always moves it, the wheel zooms.");
            cut_left(&row, S(4));
            tool_button(v, cut_left(&row, bw), "paint", TOOL_PAINT, ok, "Paint the chosen label with the brush (key 2)");
            cut_left(&row, S(4));
            tool_button(v, cut_left(&row, bw), "erase", TOOL_ERASE, ok, "Erase with the brush (key 1)");
            cut_left(&row, S(4));
            tool_button(v, cut_left(&row, bw), "fill", TOOL_FILL, ok, "Fill the area you click with the chosen label (key 4)");
            cut_left(&row, S(4));
            tool_button(v, row, "pick", TOOL_PICK, ok, "Take the label you click as the label to paint (key 5)");
            cut_top(col, S(4));
            row = cut_top(col, ROW);
            ui_label(cut_left(&row, lw), "label", T.text_dim);
            if (l->colors == COLORS_BUDS) {
                int bw2 = (row.w - S(4)) / 2;
                if (ui_button(cut_left(&row, bw2), "1  bud", l->selected == 1 ? UI_ON : 0)) { l->selected = 1; if (ok) v->tool = TOOL_PAINT; }
                cut_left(&row, S(4));
                if (ui_button(row, "3  mother", l->selected == 3 ? UI_ON : 0)) { l->selected = 3; if (ok) v->tool = TOOL_PAINT; }
            } else {
                double value = l->selected;
                if (ui_number(cut_left(&row, S(110)), "label number", &value, 0, 1e9, 1, 0, 0)) l->selected = (i32)value;
                Rect sw = cut_left(&row, S(30));
                draw_round(rect(sw.x + S(8), sw.y + S(5), S(16), S(16)), S(3), l->selected ? viewer_label_color(l->selected) : T.field);
                Rect nb = cut_right(&row, S(52));
                if (ui_button(nb, "new", 0)) {
                    i32 top = 0;
                    for (size_t i = 0; i < arr_count(l->data); i++) top = MAX(top, lab_get(l, i));
                    l->selected = top + 1;
                }
                ui_tooltip(nb, "A label that is not used yet (key M)");
            }
            cut_top(col, S(4));
            row = cut_top(col, ROW);
            ui_label(cut_left(&row, lw), "brush", T.text_dim);
            double b = l->brush;
            if (ui_number(cut_right(&row, S(86)), "brush size", &b, 1, 200, 1, 0, 0)) l->brush = (int)b;
            cut_right(&row, S(4));
            b = l->brush;
            if (ui_slider(row, "brush slider", &b, 1, 60, 0)) l->brush = MAX((int)(b + 0.5), 1);
            cut_top(col, S(4));
            row = cut_top(col, ROW);
            cut_left(&row, lw);
            int bw3 = (row.w - S(4)) / 2;
            if (ui_button(cut_left(&row, bw3), "undo", v->undo.n ? 0 : UI_DISABLED)) viewer_undo(v);
            ui_tooltip(rect(row.x - bw3, row.y, bw3, ROW), "Ctrl+Z");
            cut_left(&row, S(4));
            if (ui_button(row, "redo", v->redo.n ? 0 : UI_DISABLED)) viewer_redo(v);
            ui_tooltip(row, "Ctrl+Shift+Z or Ctrl+Y");
            if (v->max_proj && l->data.d > 1) { cut_top(col, S(4)); ui_wrap(col, "Turn off \"max projection\" to paint in a stack.", T.warn); }
        }
    } else if (l->kind == LAYER_POINTS) {
        if (l->has_z && v->nz > 1) {
            row = cut_top(col, ROW);
            ui_label(cut_left(&row, lw), "planes \xc2\xb1", T.text_dim);
            double zr = l->z_range;
            if (ui_number(cut_right(&row, S(86)), "z range", &zr, 0, 100, 1, 0, 0)) l->z_range = (int)zr;
            ui_tooltip(row, "Spots are shown on the planes this close to their own");
        }
        char t[64];
        snprintf(t, sizeof t, "%d %s", l->points.n, l->symbol == SYM_SQUARE ? "box(es)" : l->symbol == SYM_TEXT ? "label(s)" : "spot(s)");
        row = cut_top(col, S(22));
        cut_left(&row, lw);
        ui_label(row, t, T.text_dim);
    } else {
        char t[64];
        snprintf(t, sizeof t, "%d shape(s)", l->shapes.n);
        row = cut_top(col, S(22));
        cut_left(&row, lw);
        ui_label(row, t, T.text_dim);
    }
}

void viewer_keys(Viewer *v) {
    Layer *l = v->selected;
    bool ok = can_edit(v);
    if (ui_key('Z', MOD_CTRL)) viewer_undo(v);
    if (ui_key('Z', MOD_CTRL | MOD_SHIFT) || ui_key('Y', MOD_CTRL)) viewer_redo(v);
    if (ok && ui_key('1', 0)) v->tool = TOOL_ERASE;
    if (ok && ui_key('2', 0)) v->tool = TOOL_PAINT;
    if (ok && ui_key('4', 0)) v->tool = TOOL_FILL;
    if (ok && ui_key('5', 0)) v->tool = TOOL_PICK;
    if (ui_key('6', 0)) v->tool = TOOL_PAN;
    if (ui_key('N', 0)) cells_check_next(v);
    if ((v->area_wanted || v->area_drag) && ui_key(KEY_ESCAPE, 0)) v->area_wanted = v->area_drag = false;
    if (cells_chosen() && ui_key(KEY_ESCAPE, 0)) cells_choose(v, 0, false);
    if (l && l->kind == LAYER_LABELS && l->editable) {
        if (ui_key('[', 0)) l->brush = MAX(l->brush - (l->brush > 10 ? 2 : 1), 1);
        if (ui_key(']', 0)) l->brush = MIN(l->brush + (l->brush >= 10 ? 2 : 1), 200);
        if (l->colors != COLORS_BUDS) {
            if (ui_key('-', 0)) l->selected = MAX(l->selected - 1, 0);
            if (ui_key('=', 0)) l->selected++;
            if (ui_key('M', 0)) { i32 top = 0; for (size_t i = 0; i < arr_count(l->data); i++) top = MAX(top, lab_get(l, i)); l->selected = top + 1; }
        }
    }
    if (ui_key('3', 0)) view3d_toggle(v);
    if (l && can_remove(v, l) && ui_key(KEY_DELETE, 0)) { v->doomed = l; ui_refresh(); }
    if (l && ui_key('V', 0)) { l->visible = !l->visible; l->wanted = -1; viewer_changed(v); }
    if (v->three) view3d_keys(v);
    else if (v->nz > 1 && !v->max_proj) {
        if (ui_key(KEY_LEFT, 0) || ui_key(KEY_DOWN, 0)) { v->z = MAX(v->z - 1, 0); viewer_changed(v); }
        if (ui_key(KEY_RIGHT, 0) || ui_key(KEY_UP, 0)) { v->z = MIN(v->z + 1, v->nz - 1); viewer_changed(v); }
    }
    if (ui_key(KEY_HOME, 0) || ui_key('R', MOD_CTRL)) { v->fit = true; ui_refresh(); }
    if (v->canvas.w > 0) {
        if (ui_key('=', MOD_CTRL)) zoom_by_wheel(v, 1.25, v->canvas.x + v->canvas.w / 2, v->canvas.y + v->canvas.h / 2);
        if (ui_key('-', MOD_CTRL)) zoom_by_wheel(v, 0.8, v->canvas.x + v->canvas.w / 2, v->canvas.y + v->canvas.h / 2);
    }
}
