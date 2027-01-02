/* cells.c - see cells.h. Everything that takes time is done once per change of the masks (cells_of_view) or once per
   lit cell (its outline); a frame only draws the few outlines that are lit. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "cells.h"
#include "marks.h"

#define CELLS "DIC masks"
#define BUDS "bud masks"
#define LINKS "bud \xe2\x86\x92 mother links"

/* ================================================================================== what is known of the cells */
static struct {
    Cells c;
    int cap;
    /* what it was made from */
    const Viewer *v;
    const void *cells, *buds;
    long edits;
    u32 layers;
    bool ok;
} I;

static Layer *mask(Viewer *v, const char *name, PType type) {
    Layer *l = viewer_find(v, name);
    return l && l->kind == LAYER_LABELS && l->data.type == type && l->data.d == 1 ? l : NULL;
}
static Layer *buds_like(Viewer *v, const Layer *cells) {
    Layer *b = mask(v, BUDS, U8);
    return b && cells && b->data.h == cells->data.h && b->data.w == cells->data.w ? b : NULL;
}
static u32 layers_key(const Viewer *v) {
    u32 k = 2166136261u;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        k = (k ^ (u32)(uintptr_t)l ^ (u32)(l->born * 1000) ^ (u32)(l->kind == LAYER_POINTS ? l->points.n : 0)) * 16777619u;
    }
    return k;
}
typedef struct { int area, bud, y0, x0, y1, x1; i64 sy, sx; } Part;
typedef struct { const i32 *cells; const u8 *buds; int h, w, bands, top; Part *part; } CountJob;
static void count_band(void *ctx, int b) {
    CountJob *j = ctx;
    Part *p = j->part + (size_t)b * (size_t)(j->top + 1);
    int ya = (int)((i64)j->h * b / j->bands), yb = (int)((i64)j->h * (b + 1) / j->bands), w = j->w;
    for (int y = ya; y < yb; y++) {
        const i32 *row = j->cells + (size_t)y * (size_t)w;
        const u8 *bud = j->buds ? j->buds + (size_t)y * (size_t)w : NULL;
        for (int x = 0; x < w;) {
            i32 label = row[x];
            int from = x++;
            while (x < w && row[x] == label) x++;
            if (label <= 0) continue;
            Part *q = &p[label];
            if (!q->area) { q->y0 = y; q->x0 = from; q->x1 = x; }
            q->area += x - from;
            q->x0 = MIN(q->x0, from); q->x1 = MAX(q->x1, x); q->y1 = y + 1;
            int n = x - from, on = 0;
            i64 sum = (i64)(from + x - 1) * n / 2;
            if (bud) for (int k = from; k < x; k++) if (bud[k] == 1) { on++; sum -= k; }
            q->bud += on; q->sy += (i64)y * (n - on); q->sx += sum;
        }
    }
}
/* A bud that was in no mask is dealt with as soon as it is painted and linked: the cell beside it, which had none, has a bud in the
   ring, however roughly it was painted, or the middle of the ring belongs to a cell (another mother). Paint alone is not enough.
   After an undo the question is open again. */
bool cells_mark_done(Viewer *v, const VPoint *p) {
    if (!p->ring) return false;
    const Layer *cl = mask(v, CELLS, I32), *bl = buds_like(v, cl);
    if (!cl) return false;
    int r = MAX((int)(p->size / 2), 1), core = MAX((int)((p->size - 10) * 0.3), 1), middle = 0, taken = 0, painted = 0, linked = 0;
    for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++) {
        int d = y * y + x * x;
        if (d > r * r) continue;
        i32 label = viewer_label_at(cl, 0, (int)p->y + y, (int)p->x + x);
        if (d <= core * core) { middle++; taken += label > 0; }
        if (bl && viewer_label_at(bl, 0, (int)p->y + y, (int)p->x + x) == 1 && (label == 0 || label == p->cell)) { painted++; linked += label != 0; }
    }
    return taken * 4 > middle || (linked >= 15 && linked * 10 >= painted * 9);
}
static void index_make(Viewer *v, const Layer *cl, const Layer *bl) {
    Cells *c = &I.c;
    int h = cl->data.h, w = cl->data.w;
    const i32 *m = cl->data.p;
    i32 top = 0;
    for (size_t i = 0, n = (size_t)h * (size_t)w; i < n; i++) top = MAX(top, m[i]);
    CountJob j = { m, bl ? bl->data.p : NULL, h, w, (size_t)h * (size_t)w < 100000 ? 1 : MIN(cpu_count(), 16), top, NULL };
    j.part = NEW(Part, (size_t)j.bands * ((size_t)top + 1));
    parallel_draw(j.bands, count_band, &j);
    mem_free(c->v); mem_free(c->at);
    c->at = NEW_RAW(int, (size_t)top + 1); c->top = top; c->n = 0; c->channels = c->flagged = 0;
    c->v = NEW(Cell, (size_t)top + 1);
    for (i32 k = 0; k <= top; k++) {
        c->at[k] = -1;
        Cell x = { .label = k };
        i64 sy = 0, sx = 0;
        for (int b = 0; k && b < j.bands; b++) {
            const Part *p = &j.part[(size_t)b * (size_t)(top + 1) + (size_t)k];
            if (!p->area) continue;
            if (!x.area) { x.y0 = p->y0; x.x0 = p->x0; x.x1 = p->x1; }
            x.area += p->area; x.bud_area += p->bud; sy += p->sy; sx += p->sx;
            x.x0 = MIN(x.x0, p->x0); x.x1 = MAX(x.x1, p->x1); x.y1 = p->y1;
        }
        if (x.area > x.bud_area) { x.cy = (double)sy / (x.area - x.bud_area); x.cx = (double)sx / (x.area - x.bud_area); }
        if (x.area) { c->at[k] = c->n; c->v[c->n++] = x; }
    }
    mem_free(j.part);
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (l->kind != LAYER_POINTS) continue;
        if (l->symbol == SYM_DISC && *l->channel && c->channels < CELL_CHANNELS) {      /* the detected spots of a channel */
            bool seen = false;
            for (int k = 0; k < c->channels; k++) seen |= str_eq(c->channel[k].name, l->channel);
            if (seen) continue;
            int k = c->channels++;
            c->channel[k].name = l->channel;
            const Layer *image = viewer_find(v, l->channel);
            c->channel[k].color = image && image->kind == LAYER_IMAGE ? viewer_colormap_color(image->cmap) : l->points.n ? l->points.v[0].color : 0xffffffff;
            for (int s = 0; s < l->points.n; s++) {
                i32 label = viewer_label_at(cl, 0, (int)l->points.v[s].y, (int)l->points.v[s].x);
                if (label > 0) c->v[c->at[label]].spots[k]++;
            }
        } else if (l->symbol == SYM_TEXT || l->symbol == SYM_SQUARE) {
            for (int s = 0; s < l->points.n; s++) {
                const VPoint *p = &l->points.v[s];
                Cell *x = p->cell > 0 && p->cell <= top && c->at[p->cell] >= 0 ? &c->v[c->at[p->cell]] : NULL;
                if (l->symbol == SYM_TEXT && x) x->phase = p->text;
            }
            /* a cell is marked once: what is said of two cells together goes before what is said of one */
            for (int pass = 0; l->symbol == SYM_SQUARE && pass < 2; pass++) for (int s = 0; s < l->points.n; s++) {
                const VPoint *p = &l->points.v[s];
                if ((p->other > 0) != !pass || cells_mark_done(v, p)) continue;
                for (int k = 0; k < 2; k++) {
                    i32 label = k ? p->other : p->cell;
                    Cell *x = label > 0 && label <= top && c->at[label] >= 0 ? &c->v[c->at[label]] : NULL;
                    if (!x || x->flag) continue;
                    const Mark *m = mark_of(p->text);
                    x->flag = m ? m->name : p->text; x->check = m ? m->check : NULL; x->flag_color = p->color; c->flagged++;
                }
            }
        }
    }
}
const Cells *cells_of_view(Viewer *v) {
    Layer *cl = mask(v, CELLS, I32);
    if (!cl) { I.ok = false; return NULL; }
    Layer *bl = buds_like(v, cl);
    u32 key = layers_key(v);
    bool same = I.v == v && I.cells == cl->data.p && I.buds == (bl ? bl->data.p : NULL) && I.layers == key;
    if (I.ok && same && (I.edits == v->edits || v->stroke)) return &I.c;      /* a stroke counts when it is finished */
    index_make(v, cl, bl);
    I.v = v; I.cells = cl->data.p; I.buds = bl ? bl->data.p : NULL; I.edits = v->edits; I.layers = key; I.ok = true;
    return &I.c;
}
const Cell *cell_find(const Cells *c, i32 label) { return c && label > 0 && label <= c->top && c->at[label] >= 0 ? &c->v[c->at[label]] : NULL; }

/* ================================================================================== outlines */
typedef struct { float *xy; int n, cap; int *end; int loops, loops_cap; bool open; } Outline;      /* x, y in pixels of the image */
static void outline_free(Outline *o) { mem_free(o->xy); mem_free(o->end); memset(o, 0, sizeof *o); }

/* The border of the pixels that are set in m (w x h, its outermost pixels are 0), as closed lines along the pixel edges,
   the steps smoothed away. */
static void outline_trace(Outline *o, const u8 *m, int w, int h, int x0, int y0) {
    int cw = w + 1;
    u8 *out = NEW(u8, (size_t)cw * (size_t)(h + 1));           /* per corner: the directions in which an edge leaves it */
    struct { int *v; int n, cap; } starts = {0};
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) {
        const u8 *p = m + (size_t)y * (size_t)w + x;
        if (!*p) continue;
        u8 *c = out + (size_t)y * (size_t)cw + x;
        if (!p[-w]) { c[0] |= 1; PUSH(starts, y * cw + x); }   /* right, along the top; every closed line has one of these */
        if (!p[1]) c[1] |= 2;                                  /* down */
        if (!p[w]) c[cw + 1] |= 4;                             /* left */
        if (!p[-1]) c[cw] |= 8;                                /* up */
    }
    static const int dx[4] = { 1, 0, -1, 0 }, dy[4] = { 0, 1, 0, -1 };
    struct { float *v; int n, cap; } raw = {0}, xy = {0};
    struct { int *v; int n, cap; } end = {0};
    for (int s = 0; s < starts.n; s++) {
        int at = starts.v[s], d = 0;
        if (!(out[at] & 1)) continue;
        raw.n = 0;
        for (;;) {
            out[at] &= (u8)~(1 << d);
            int x = at % cw, y = at / cw;
            PUSH(raw, x + dx[d] * 0.5f); PUSH(raw, y + dy[d] * 0.5f);
            at = (y + dy[d]) * cw + x + dx[d];
            int next = -1;
            for (int t = 1; t >= -1 && next < 0; t--) if (out[at] >> ((d + t) & 3) & 1) next = (d + t) & 3;
            if (next < 0) break;
            d = next;
        }
        int n = raw.n / 2, step = n > 60 ? 2 : 1, reach = n >= 12 ? 3 : 0;
        for (int i = 0; i < n; i += step) {
            float sx = 0, sy = 0, sum = 0;
            for (int k = -reach; k <= reach; k++) {
                int q = ((i + k) % n + n) % n;
                float g = (float)(reach + 1 - abs(k));
                sx += raw.v[2 * q] * g; sy += raw.v[2 * q + 1] * g; sum += g;
            }
            PUSH(xy, sx / sum + (float)x0); PUSH(xy, sy / sum + (float)y0);
        }
        PUSH(end, xy.n / 2);
    }
    mem_free(raw.v); mem_free(starts.v); mem_free(out);
    o->xy = xy.v; o->n = xy.n / 2; o->end = end.v; o->loops = end.n;
}
enum { WHOLE, MOTHER, BUD_PART };                             /* a mother and her bud have the same number: the bud mask tells them apart */
static void outline_cell(Outline *o, const Layer *cl, const Layer *bl, const Cell *c, int part) {
    int w = c->x1 - c->x0 + 2, h = c->y1 - c->y0 + 2;
    u8 *m = NEW(u8, (size_t)w * (size_t)h);
    for (int y = c->y0; y < c->y1; y++) {
        const i32 *row = (const i32 *)cl->data.p + (size_t)y * (size_t)cl->data.w;
        const u8 *bud = bl ? (const u8 *)bl->data.p + (size_t)y * (size_t)cl->data.w : NULL;
        u8 *q = m + (size_t)(y - c->y0 + 1) * (size_t)w + 1 - c->x0;
        for (int x = c->x0; x < c->x1; x++) q[x] = row[x] == c->label && (part == WHOLE || !bud || (bud[x] == 1) == (part == BUD_PART));
    }
    outline_trace(o, m, w, h, c->x0 - 1, c->y0 - 1);
    mem_free(m);
}

/* ---- the outlines that are always there: cells to look at, and the edge where a phase is written ---- */
typedef struct { i32 label; Outline o; float ax, ay, nx, ny; } Contour;      /* a: the place on the outline for the phase, n: from there away from the cell */
static struct { Contour *v; int n, cap; const void *cells; long edits; } contours;
static i32 hovered;                                         /* the cell under the mouse in the last picture */
static void contours_free(void) { for (int i = 0; i < contours.n; i++) outline_free(&contours.v[i].o); contours.n = 0; }
static Contour *contour_of(Viewer *v, i32 label) {
    const Cell *c = cell_find(cells_of_view(v), label);
    Layer *cl = mask(v, CELLS, I32), *bl = buds_like(v, cl);
    if (!c || !cl) return NULL;
    if (contours.cells != I.cells || contours.edits != I.edits) { contours_free(); contours.cells = I.cells; contours.edits = I.edits; }
    for (int i = 0; i < contours.n; i++) if (contours.v[i].label == label) return contours.v[i].o.n ? &contours.v[i] : NULL;
    Contour q = { .label = label };
    outline_cell(&q.o, cl, bl, c, WHOLE);
    /* the phase stands where there is room beside the cell: free of neighbours and away from the bud, rather above right than elsewhere */
    double best = -1e9;
    for (int i = 0; i < q.o.n; i += MAX(q.o.n / 48, 1)) {
        double x = q.o.xy[2 * i], y = q.o.xy[2 * i + 1], nx = x - c->cx, ny = y - c->cy, len = MAX(hypot(nx, ny), 1), score = 0;
        nx /= len; ny /= len;
        for (int k = 1; k <= 3; k++) for (int side = -1; side <= 1; side++) {
            int px = (int)(x + nx * 6 * k - ny * 5 * side), py = (int)(y + ny * 6 * k + nx * 5 * side);
            if (px < 0 || py < 0 || px >= cl->data.w || py >= cl->data.h) score -= 1.5;
            else if (viewer_label_at(cl, 0, py, px) != 0) score -= 1;
        }
        if (bl) for (int k = 0; k < 16; k++) {                 /* the link and the bud have their own place */
            double a = k * 0.3927, far = k & 1 ? 9 : 20;
            if (viewer_label_at(bl, 0, (int)(y + far * sin(a)), (int)(x + far * cos(a))) == 1) score -= 1.6;
        }
        score += 0.9 * nx - 0.9 * ny;
        if (score > best) { best = score; q.ax = (float)x; q.ay = (float)y; q.nx = (float)nx; q.ny = (float)ny; }
    }
    PUSH(contours, q);
    return q.o.n ? &contours.v[contours.n - 1] : NULL;
}
/* at: how far from the outline the line runs, outside; reach: the light beyond it; near..: only around this place; gap..: not here */
typedef struct { double at, line, reach, glow, alpha; Color c; double nx, ny, near, gx, gy, gap; } Look;
typedef struct { const Viewer *v; const Layer *cl; Contour *const *cs; int n; const Look *k; Rect b; u16 *map; const float *seg; int segs; double R; float light[1024]; u32 *px; int pw; } ContourJob;
enum { CONTOUR_ROWS = 24 };
static void contour_rows(void *ctx, int band) {
    const ContourJob *j = ctx;
    const Look *k = j->k;
    Rect b = j->b;
    int from = band * CONTOUR_ROWS, to = MIN(from + CONTOUR_ROWS, b.h);
    double R = j->R, z = j->v->zoom, all = k->alpha * (k->c >> 24) / 255.0;
    float R2 = (float)(R * R), unit = (float)(65535 / R);
    for (int s = 0; s < j->segs; s++) {
        const float *q = j->seg + 4 * s;
        float px = q[0], py = q[1], dx = q[2] - px, dy = q[3] - py, len2 = dx * dx + dy * dy, inv = len2 > 0 ? 1 / len2 : 0;
        int ay = MAX((int)floor(MIN(py, q[3]) - R), from), by = MIN((int)ceil(MAX(py, q[3]) + R), to - 1);
        if (ay > by) continue;
        int ax = MAX((int)floor(MIN(px, q[2]) - R), 0), bx = MIN((int)ceil(MAX(px, q[2]) + R), b.w - 1);
        for (int yy = ay; yy <= by; yy++) {
            u16 *g = j->map + (size_t)yy * (size_t)b.w;
            float fy = yy + 0.5f - py;
            for (int xx = ax; xx <= bx; xx++) {
                float fx = xx + 0.5f - px, t = CLAMP((fx * dx + fy * dy) * inv, 0.f, 1.f), ex = fx - t * dx, ey = fy - t * dy, d2 = ex * ex + ey * ey;
                if (d2 >= R2) continue;
                u16 near = (u16)(65535 - sqrtf(d2) * unit);
                if (near > g[xx]) g[xx] = near;
            }
        }
    }
    u32 crb = k->c & 0xff00ff, cg = k->c & 0x00ff00;
    for (int y = from; y < to; y++) {
        const u16 *g = j->map + (size_t)y * (size_t)b.w;
        u32 *p = j->px + (size_t)(b.y + y) * (size_t)j->pw + b.x;
        for (int x = 0; x < b.w; x++) {
            if (!g[x]) continue;
            float a = j->light[g[x] >> 6];
            if (a <= 0.004) continue;
            double X = b.x + x + 0.5, Y = b.y + y + 0.5;
            if (k->at > 0) {                                   /* only outside of the cells */
                i32 in = viewer_label_at(j->cl, 0, (int)floor(j->v->oy + (Y - j->v->canvas.y) / z), (int)floor(j->v->ox + (X - j->v->canvas.x) / z));
                bool own = false;
                for (int i = 0; i < j->n; i++) own |= in == j->cs[i]->label;
                if (own) continue;
            }
            if (k->near > 0) a *= (float)ui_smooth(1 - MIN(hypot(X - k->nx, Y - k->ny) / k->near, 1));
            if (k->gap > 0 && fabs(X - k->gx) < 2 * k->gap && fabs(Y - k->gy) < 2 * k->gap) a *= (float)ui_smooth(CLAMP((hypot(X - k->gx, Y - k->gy) - k->gap) / (0.6 * k->gap), 0, 1));
            u32 m = (u32)(CLAMP(a * all, 0, 1) * 256), w = 256 - m;
            p[x] = ((crb * m + (p[x] & 0xff00ff) * w) >> 8 & 0xff00ff) | ((cg * m + (p[x] & 0x00ff00) * w) >> 8 & 0x00ff00);
        }
    }
}
static void contour_draw(const Viewer *v, const Layer *cl, Contour *const *cs, int n, const Look *k) {
    Rect cl_r = clip_now();
    double R = k->at + k->line / 2 + k->reach + 1, z = v->zoom, x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    int most = 0;
    for (int i = 0; i < n; i++) for (int q = 0; q < cs[i]->o.n; q++) {
        double x = v->canvas.x + (cs[i]->o.xy[2 * q] - v->ox) * z, y = v->canvas.y + (cs[i]->o.xy[2 * q + 1] - v->oy) * z;
        x0 = MIN(x0, x); x1 = MAX(x1, x); y0 = MIN(y0, y); y1 = MAX(y1, y);
    }
    if (k->near > 0) { x0 = MAX(x0, k->nx - k->near); x1 = MIN(x1, k->nx + k->near); y0 = MAX(y0, k->ny - k->near); y1 = MIN(y1, k->ny + k->near); }
    Rect b = rect_and(cl_r, rect((int)floor(x0 - R), (int)floor(y0 - R), (int)ceil(x1 - x0 + 2 * R) + 1, (int)ceil(y1 - y0 + 2 * R) + 1));
    if (b.w <= 0 || b.h <= 0) return;
    for (int i = 0; i < n; i++) most += cs[i]->o.n + cs[i]->o.loops;
    float *seg = NEW_RAW(float, (size_t)most * 4);
    ContourJob j = { .v = v, .cl = cl, .cs = cs, .n = n, .k = k, .b = b, .seg = seg, .R = R };
    for (int i = 0; i < n; i++) {
        const Outline *o = &cs[i]->o;
        for (int loop = 0, from = 0; loop < o->loops; from = o->end[loop++]) {
            int m = o->end[loop] - from;
            double px = 0, py = 0;
            for (int q = 0; q <= m; q++) {
                const float *w = o->xy + 2 * (from + q % m);
                double x = v->canvas.x + (w[0] - v->ox) * z - b.x, y = v->canvas.y + (w[1] - v->oy) * z - b.y;
                if (!q) { px = x; py = y; continue; }
                if (q < m && fabs(x - px) + fabs(y - py) < 5 * ui_scale) continue;
                if (MAX(x, px) > -R && MIN(x, px) < b.w + R && MAX(y, py) > -R && MIN(y, py) < b.h + R) {
                    float *s = seg + 4 * j.segs++;
                    s[0] = (float)px; s[1] = (float)py; s[2] = (float)x; s[3] = (float)y;
                }
                px = x; py = y;
            }
        }
    }
    double unit = 65535 / R;
    for (int i = 0; i < 1024; i++) {                           /* the light by distance */
        double d = (65535 - i * 64 - 32) / unit, off = d - k->at, a = CLAMP(k->line / 2 + 0.5 - fabs(off), 0, 1);
        if (off > 0 && k->reach > 0) { double f = 1 - MIN(off / k->reach, 1); a = MAX(a, k->glow * f * f); }
        else if (k->at > 0) a = MAX(a, k->glow * 0.7 * (d / k->at) * (d / k->at));
        j.light[i] = (float)a;
    }
    j.map = NEW(u16, (size_t)b.w * (size_t)b.h);               /* how near the outline is: 0 = R or further */
    j.px = ui_pixels(&j.pw);
    if (j.segs) parallel_draw((b.h + CONTOUR_ROWS - 1) / CONTOUR_ROWS, contour_rows, &j);
    mem_free(j.map);
    mem_free(seg);
}
static void phase_place(const Viewer *v, const Contour *c, double *x, double *y) {
    double away = 9 * ui_scale;
    *x = v->canvas.x + (c->ax - v->ox) * v->zoom + c->nx * away * 1.15; *y = v->canvas.y + (c->ay - v->oy) * v->zoom + c->ny * away;
}

/* A line with a soft glow around it. The light is gathered in one map first, so that it is even where parts of the line meet. */
static void (*place)(double x, double y, double level, double *sx, double *sy);      /* the 3D view: where a point lies in the window; NULL: flat */
static u8 *glow;
static int glow_cap;
static void glow_level(const Viewer *v, const Outline *o, double alpha, double wide, Color c, double level) {
    if (alpha <= 0.004 || !o->n) return;
    Rect cl = clip_now();
    if (cl.w <= 0 || cl.h <= 0) return;
    if (glow_cap < cl.w * cl.h) { mem_free(glow); glow_cap = cl.w * cl.h; glow = NEW(u8, glow_cap); }      /* always left empty */
    double core = 0.95 * ui_scale, R = (5 + 6 * wide) * ui_scale + core, k = v->zoom;
    double halo = 0.34 * 255;
    int ax0 = cl.w, ay0 = cl.h, ax1 = 0, ay1 = 0, from = 0;
    float R2 = (float)(R * R);
    for (int loop = 0; loop < o->loops; loop++) {
        int to = o->end[loop], n = to - from;
        double px = 0, py = 0;
        for (int i = 0; i <= n - (o->open ? 1 : 0); i++) {
            const float *q = o->xy + 2 * (from + i % n);
            double x = v->canvas.x + (q[0] - v->ox) * k - cl.x, y = v->canvas.y + (q[1] - v->oy) * k - cl.y;
            if (place) { place(q[0], q[1], level, &x, &y); x -= cl.x; y -= cl.y; }
            if (!i) { px = x; py = y; continue; }
            bool last = i == n - (o->open ? 1 : 0);
            if (!last && fabs(x - px) + fabs(y - py) < 1.5) continue;      /* seen from afar: fewer, longer pieces */
            int x0 = MAX((int)floor(MIN(px, x) - R), 0), x1 = MIN((int)ceil(MAX(px, x) + R), cl.w - 1);
            int y0 = MAX((int)floor(MIN(py, y) - R), 0), y1 = MIN((int)ceil(MAX(py, y) + R), cl.h - 1);
            if (x0 <= x1 && y0 <= y1) {
                float dx = (float)(x - px), dy = (float)(y - py), len2 = dx * dx + dy * dy, inv = len2 > 0 ? 1 / len2 : 0;
                ax0 = MIN(ax0, x0); ax1 = MAX(ax1, x1 + 1); ay0 = MIN(ay0, y0); ay1 = MAX(ay1, y1 + 1);
                for (int yy = y0; yy <= y1; yy++) {
                    u8 *g = glow + (size_t)yy * (size_t)cl.w;
                    float fy = yy + 0.5f - (float)py;
                    for (int xx = x0; xx <= x1; xx++) {
                        float fx = xx + 0.5f - (float)px, t = CLAMP((fx * dx + fy * dy) * inv, 0.f, 1.f);
                        float ex = fx - t * dx, ey = fy - t * dy, d2 = ex * ex + ey * ey;
                        if (d2 >= R2) continue;
                        float d = sqrtf(d2), a = 1 - d / (float)R;
                        a = a * a * (float)halo;
                        float line = ((float)core + 0.5f - d) * 255;
                        if (line > a) a = MIN(line, 255.f);
                        if (a > g[xx]) g[xx] = (u8)a;
                    }
                }
            }
            px = x; py = y;
        }
        from = to;
    }
    int pw;
    u32 *px = ui_pixels(&pw), al = (u32)(CLAMP(alpha, 0, 1) * 256);
    u32 crb = c & 0xff00ff, cg = c & 0x00ff00;
    for (int y = ay0; y < ay1; y++) {
        u8 *g = glow + (size_t)y * (size_t)cl.w;
        u32 *p = px + (size_t)(cl.y + y) * (size_t)pw + cl.x;
        for (int x = ax0; x < ax1; x++) {
            if (!g[x]) continue;
            u32 a = g[x] * al >> 8, b = 256 - a;
            p[x] = ((crb * a + (p[x] & 0xff00ff) * b) >> 8 & 0xff00ff) | ((cg * a + (p[x] & 0x00ff00) * b) >> 8 & 0x00ff00);
        }
        memset(g + ax0, 0, (size_t)MAX(ax1 - ax0, 0));
    }
}

static void glow_draw(const Viewer *v, const Outline *o, double alpha, double wide, Color c) {
    if (place) glow_level(v, o, alpha * 0.55, wide, c, 0);
    glow_level(v, o, alpha, wide, c, 1);
}

static double marks_since;                                    /* when the marks of this image came up */
static i32 lit_mark(const i32 *l, int n) { for (int i = 0; i < n; i++) if (l[i] && l[i] == hovered) return l[i]; return 0; }
bool cells_mark(Viewer *v, i32 label, i32 other, Color c, double alpha) {
    const Cells *cs = cells_of_view(v);
    const Cell *a = cell_find(cs, label), *b = cell_find(cs, other);
    if (!a && !b) return false;
    Layer *cl = mask(v, CELLS, I32), *phases = viewer_find(v, "cell cycle");
    i32 both[2] = { a ? label : 0, b ? other : 0 };
    double near = ui_ease(ui_id("mark") ^ (Id)label * 2654435761u ^ (Id)other * 40503u, lit_mark(both, 2) != 0, 0.14);
    if (place) {                                               /* the 3D view: on the floor, around the foot of the cell */
        for (int i = 0; i < 2; i++) { Contour *q = both[i] ? contour_of(v, both[i]) : NULL; if (q) glow_level(v, &q->o, alpha * (0.6 + 0.4 * near), 0.2, c, 0); }
        return true;
    }
    if (a) contour_of(v, label);                               /* made first: the list may move when one is added */
    if (b) contour_of(v, other);
    Contour *q[2];
    int n = 0;
    for (int i = 0; i < 2; i++) if (both[i] && (q[n] = contour_of(v, both[i]))) n++;
    if (!n) return true;
    /* seen at a glance, also on a whole field, where a cell is as small as a letter. When an image opens they breathe twice */
    if (!marks_since) marks_since = now();
    double t = ui_motion ? ui_since(marks_since + 0.4, 2.6) : 1, breath = t > 0 && t < 1 ? sin(t * 6.2831853) * sin(t * 6.2831853) : 0;
    Look k = { .at = CLAMP(4 * v->zoom, 2.2, 4.5) * ui_scale, .line = (2.1 + 0.4 * near) * ui_scale, .reach = (CLAMP(14 * v->zoom, 8, 12) + 5 * breath) * ui_scale,
               .glow = 0.55 + 0.15 * near + 0.25 * breath, .alpha = alpha, .c = c };
    for (int i = 0; i < n && phases && phases->visible && phases->opacity > 0; i++) {
        const Cell *x = cell_find(cs, q[i]->label);
        if (x && x->phase) { phase_place(v, q[i], &k.gx, &k.gy); k.gap = 7 * ui_scale; }
    }
    contour_draw(v, cl, q, n, &k);
    return true;
}
bool cells_phase(Viewer *v, i32 label, const char *phase, double alpha, Rect *at) {
    Contour *c = contour_of(v, label);
    Layer *cl = mask(v, CELLS, I32);
    if (!c || place) return false;
    double x, y, size = 0;
    phase_place(v, c, &x, &y);
    const Cell *cell = cell_find(&I.c, label);
    if (cell) size = MAX(cell->x1 - cell->x0, cell->y1 - cell->y0) * v->zoom;
    /* the edge of the cell takes the colour of its phase there, and fades back into its own */
    Look k = { .line = 2.1 * ui_scale, .alpha = alpha, .c = viewer_phase_color(phase), .near = CLAMP(size * 0.5, 9 * ui_scale, 34 * ui_scale) };
    k.nx = v->canvas.x + (c->ax - v->ox) * v->zoom; k.ny = v->canvas.y + (c->ay - v->oy) * v->zoom;
    contour_draw(v, cl, &c, 1, &k);
    *at = viewer_phase(x, y, phase, alpha);
    return true;
}

/* ================================================================================== the lights */
typedef struct { i32 label; int part; long edits; const void *cells; Outline o; double a, want; Color c; } Light;
static Light light[16];
static struct { Outline o; double since; Color c; } flash[6];
static i32 asked, chosen;                                     /* asked: by the list, for this frame */
static double chosen_since, lights_t;
static struct { i32 label; double a, t; } focus;                /* the chosen cell stays bright, the rest is dimmed: a = how far */
static struct { u8 *in; i32 top; int n; double a, t; } many;       /* the selected cells of the plots; in[label] */
static bool many_has(i32 label) { return label > 0 && label <= many.top && many.in[label]; }
void cells_select(const i32 *labels, int n) {
    if (!n) { many.n = 0; return; }                              /* the marks stay until the light is out */
    mem_free(many.in);
    many.top = 0; many.n = n;
    for (int i = 0; i < n; i++) many.top = MAX(many.top, labels[i]);
    many.in = NEW(u8, many.top + 1);
    for (int i = 0; i < n; i++) if (labels[i] > 0) many.in[labels[i]] = 1;
}
static i32 card_label;
static double card_since, card_seen;

#define LIGHT_CELL 0xfff2f6ff
#define LIGHT_BUD 0xffff9a8f
static void light_up(Viewer *v, const Cells *cs, i32 label, int part, double want, Color c) {
    Layer *cl = mask(v, CELLS, I32), *bl = buds_like(v, cl);
    const Cell *cell = cell_find(cs, label);
    if (!cell || !cl) return;
    int free_one = 0;
    for (int i = 0; i < COUNT(light); i++) {
        Light *l = &light[i];
        if (l->label == label && l->part == part && l->edits == I.edits && l->cells == cl->data.p) {
            if (want > l->want) { l->want = want; l->c = c; }
            return;
        }
        if (!l->label || (light[free_one].label && l->a < light[free_one].a)) free_one = i;
    }
    Light *l = &light[free_one];
    outline_free(&l->o);
    outline_cell(&l->o, cl, bl, cell, part);
    /* some of the light is there at once: the answer to the mouse must not wait for the fade */
    l->label = label; l->part = part; l->edits = I.edits; l->cells = cl->data.p; l->a = 0.4 * want; l->want = want; l->c = c;
}
/* a cell with its bud: the part under the mouse bright, the other one softer */
static void light_cell(Viewer *v, const Cells *cs, i32 label, int part, double want) {
    const Cell *c = cell_find(cs, label);
    if (!c) return;
    if (!c->bud_area) { light_up(v, cs, label, WHOLE, want, LIGHT_CELL); return; }
    light_up(v, cs, label, MOTHER, want * (part == BUD_PART ? 0.62 : 1), LIGHT_CELL);
    light_up(v, cs, label, BUD_PART, want * (part == MOTHER ? 0.62 : 1), LIGHT_BUD);
}
void cells_hover(i32 label) { asked = label; }
i32 cells_chosen(void) { return chosen; }
void cells_choose(Viewer *v, i32 label, bool go) {
    chosen = label;
    chosen_since = now();
    const Cell *c = cell_find(cells_of_view(v), label);
    if (c && go) viewer_go_to(v, c->y0, c->x0, c->y1, c->x1);
    ui_refresh();
}
/* ---- from one cell to check to the next, in the order of their numbers ---- */
static bool to_check(Viewer *v, const Cells *cs, i32 label) {
    const Cell *c = cell_find(cs, label);
    if (!c) return false;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (l->kind == LAYER_POINTS && l->symbol == SYM_SQUARE) {      /* two cells of one question count once */
            for (int k = 0; k < l->points.n; k++) if (l->points.v[k].other == label && cell_find(cs, l->points.v[k].cell)) return false;
            for (int k = 0; k < l->points.n; k++) if (l->points.v[k].cell == label && !cells_mark_done(v, &l->points.v[k])) return true;
        } else if (l->kind == LAYER_SHAPES && mark_of(l->name)) {
            for (int k = 0; k < l->shapes.n; k++) {
                const VShape *s = &l->shapes.v[k];
                if (viewer_label_at(mask(v, CELLS, I32), 0, (int)((s->y0 + s->y1) / 2), (int)((s->x0 + s->x1) / 2)) == label) return true;
            }
        }
    }
    return false;
}
static int check_place(Viewer *v, i32 *next, int *at) {        /* how many there are; next: the one after the chosen cell; at: which one that is chosen, 0: none */
    const Cells *cs = cells_of_view(v);
    static i32 last;                                           /* goes on from there when no cell is chosen any more */
    if (chosen) last = chosen;
    i32 first = 0;
    int n = 0;
    *next = 0; *at = 0;
    for (int i = 0; cs && i < cs->n; i++) {
        i32 label = cs->v[i].label;
        if (!to_check(v, cs, label)) continue;
        n++;
        if (!first) first = label;
        if (!*next && label > last) *next = label;
        if (label == chosen) *at = n;
    }
    if (!*next) *next = first;
    return n;
}
int cells_to_check(Viewer *v) { i32 next; int at; return check_place(v, &next, &at); }
void cells_check_next(Viewer *v) {
    i32 next; int at;
    if (!check_place(v, &next, &at)) return;
    for (int i = 0; i < v->layers.n; i++) {                    /* hidden marks come back: they are asked for */
        Layer *l = v->layers.v[i];
        if (((l->kind == LAYER_POINTS && l->symbol == SYM_SQUARE) || (l->kind == LAYER_SHAPES && mark_of(l->name))) && !l->visible) { l->visible = true; l->wanted = -1; viewer_changed(v); }
    }
    cells_choose(v, next, false);
    /* with what is around it: a tiny bud must not fill the view, and the next cell comes at the same size */
    const Cell *c = cell_find(cells_of_view(v), next);
    int pad = MAX((150 - MAX(c->y1 - c->y0, c->x1 - c->x0)) / 2, 0);
    viewer_go_to(v, c->y0 - pad, c->x0 - pad, c->y1 + pad, c->x1 + pad);
}
void cells_check_button(Viewer *v, Rect r) {
    i32 next; int at, n = check_place(v, &next, &at);
    if (!n) return;
    char t[48];
    if (at) snprintf(t, sizeof t, "   %d of %d to check", at, n); else snprintf(t, sizeof t, "   %d to check", n);
    if (ui_button(r, t, 0)) cells_check_next(v);
    draw_ring(r.x + S(12), r.y + r.h / 2.0, 3.6 * ui_scale, 1.8 * ui_scale, CHECK_COLOR);
    ui_tooltip(r, "Go to the next cell to check (key N).");
}
void cells_forget(void) {
    for (int i = 0; i < COUNT(light); i++) { outline_free(&light[i].o); memset(&light[i], 0, sizeof light[i]); }
    for (int i = 0; i < COUNT(flash); i++) { outline_free(&flash[i].o); flash[i].since = 0; }
    contours_free(); contours.cells = NULL;
    marks_since = 0;
    chosen = asked = card_label = hovered = focus.label = 0; focus.a = 0;
    I.ok = false;
}
static int flash_slot(void) {
    int k = 0;
    for (int i = 1; i < COUNT(flash); i++) if (flash[i].since < flash[k].since) k = i;
    outline_free(&flash[k].o);
    flash[k].since = now();
    return k;
}
void cells_flash(const Layer *l, const int *idx, int n, Color c) {
    if (!ui_motion || n <= 0 || l->data.d != 1) return;
    int w = l->data.w, x0 = w, y0 = l->data.h, x1 = 0, y1 = 0;
    for (int i = 0; i < n; i++) {
        int y = idx[i] / w, x = idx[i] % w;
        x0 = MIN(x0, x); x1 = MAX(x1, x + 1); y0 = MIN(y0, y); y1 = MAX(y1, y + 1);
    }
    int mw = x1 - x0 + 2, mh = y1 - y0 + 2;
    if ((i64)mw * mh > 40000000) return;
    u8 *m = NEW(u8, (size_t)mw * (size_t)mh);
    for (int i = 0; i < n; i++) m[(size_t)(idx[i] / w - y0 + 1) * (size_t)mw + (size_t)(idx[i] % w - x0 + 1)] = 1;
    int k = flash_slot();
    outline_trace(&flash[k].o, m, mw, mh, x0 - 1, y0 - 1);
    flash[k].c = c;
    mem_free(m);
}
void cells_flash_line(const VShape *s, Color c) {
    if (!ui_motion) return;
    int k = flash_slot();
    Outline *o = &flash[k].o;
    o->xy = NEW(float, 4); o->end = NEW(int, 1);
    o->xy[0] = s->x0 + 0.5f; o->xy[1] = s->y0 + 0.5f; o->xy[2] = s->x1 + 0.5f; o->xy[3] = s->y1 + 0.5f;
    o->n = o->end[0] = 2; o->loops = 1; o->open = true;
    flash[k].c = c;
}

/* ---- the focus: everything but the chosen cell steps back softly. Worked out on a coarse grid of the window (every 4th
   pixel), blurred, so that the light has no edge ---- */
typedef struct { Rect r; const u8 *map; int mw; u32 *px; int pw, rows; double a; } DimJob;
static void dim_rows(void *ctx, int band) {
    const DimJob *j = ctx;
    int from = band * j->rows, to = MIN(from + j->rows, j->r.h);
    for (int y = from; y < to; y++) {
        const u8 *m0 = j->map + (size_t)(y >> 2) * (size_t)j->mw, *m1 = m0 + j->mw;
        int fy = y & 3;
        u32 *p = j->px + (size_t)(j->r.y + y) * (size_t)j->pw + j->r.x;
        for (int x = 0; x < j->r.w; x++) {
            int q = x >> 2, fx = x & 3;
            int light = ((m0[q] * (4 - fx) + m0[q + 1] * fx) * (4 - fy) + (m1[q] * (4 - fx) + m1[q + 1] * fx) * fy) >> 4;
            if (light >= 255) continue;
            u32 k = (u32)(256 - (255 - light) * j->a), c = p[x];
            p[x] = ((c & 0xff00ff) * k >> 8 & 0xff00ff) | ((c & 0x00ff00) * k >> 8 & 0x00ff00);
        }
    }
}
void cells_dim(Viewer *v, Rect r) {
    Layer *cl = mask(v, CELLS, I32);
    bool one = focus.label && focus.a > 0, some = many.in && many.a > 0;
    if (place || !cl || (!one && !some)) return;
    double strength = one ? MAX(focus.a, some ? many.a : 0) : many.a;
    r = rect_and(r, clip_now());
    if (r.w <= 0 || r.h <= 0) return;
    int mw = r.w / 4 + 2, mh = r.h / 4 + 2, reach = MAX((int)(1.5 * ui_scale + 0.5), 1), n = 2 * reach + 1;
    u8 *map = NEW(u8, 2 * (size_t)mw * (size_t)mh), *tmp = map + (size_t)mw * (size_t)mh;
    for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
        int iy = (int)floor(v->oy + (r.y + 4 * y - v->canvas.y) / v->zoom), ix = (int)floor(v->ox + (r.x + 4 * x - v->canvas.x) / v->zoom);
        i32 label = viewer_label_at(cl, 0, iy, ix);
        map[(size_t)y * (size_t)mw + (size_t)x] = (one && label == focus.label) || (some && !(one && focus.a >= 1) && many_has(label)) ? 255 : 0;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            int sum = 0;
            for (int k = -reach; k <= reach; k++) sum += map[(size_t)y * (size_t)mw + (size_t)CLAMP(x + k, 0, mw - 1)];
            tmp[(size_t)y * (size_t)mw + (size_t)x] = (u8)(sum / n);
        }
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            int sum = 0;
            for (int k = -reach; k <= reach; k++) sum += tmp[(size_t)CLAMP(y + k, 0, mh - 1) * (size_t)mw + (size_t)x];
            map[(size_t)y * (size_t)mw + (size_t)x] = (u8)(sum / n);
        }
    }
    /* the cell itself and a little around it are fully bright */
    for (int i = 0; i < mw * mh; i++) map[i] = (u8)MIN(map[i] * 3, 255);
    DimJob j = { .r = r, .map = map, .mw = mw, .a = 0.6 * ui_smooth(strength) * 256 / 255 };
    j.px = ui_pixels(&j.pw);
    j.rows = MAX(r.h / (cpu_count() * 2) + 1, 32);
    parallel_draw((r.h + j.rows - 1) / j.rows, dim_rows, &j);
    mem_free(map);
}
void cells_outline_chosen(Viewer *v) {
    if (!chosen || !focus.label) return;
    for (int i = 0; i < COUNT(light); i++) if (light[i].label == chosen) glow_draw(v, &light[i].o, light[i].a, 0, light[i].c);
}
static void focus_step(const Viewer *v, bool shown) {
    bool on = chosen && shown && v->tool == TOOL_PAN && !place;
    if (on) focus.label = chosen;
    double dt = CLAMP(ui_time() - focus.t, 0, 1 / 20.0);
    focus.t = ui_time();
    if (!ui_motion) focus.a = on;
    else focus.a = on ? MIN(focus.a + dt / 0.22, 1) : MAX(focus.a - dt / 0.16, 0);
    if (focus.a != (on ? 1 : 0)) ui_moving();
    if (focus.a <= 0) focus.label = 0;
}

/* the selected cells of the plots: a quiet white line around each */
static void many_step(Viewer *v, bool shown) {
    bool on = many.n > 0 && shown;
    double dt = CLAMP(ui_time() - many.t, 0, 1 / 20.0);
    many.t = ui_time();
    if (!ui_motion) many.a = on;
    else many.a = on ? MIN(many.a + dt / 0.3, 1) : MAX(many.a - dt / 0.16, 0);
    if (many.a != (on ? 1 : 0)) ui_moving();
    if (many.a <= 0 && !many.n) { mem_free(many.in); many.in = NULL; many.top = 0; }
}
static void many_draw(Viewer *v) {
    const Cells *cs = many.in && many.a > 0 ? cells_of_view(v) : NULL;
    Layer *cl = mask(v, CELLS, I32);
    double a = ui_smooth(many.a) * (focus.a > 0 ? 1 - 0.75 * focus.a : 1);
    Look k = { .line = 1.8 * ui_scale, .reach = 6 * ui_scale, .glow = 0.3, .alpha = a, .c = LIGHT_CELL };
    for (int i = 0; cs && i < cs->n; i++) {
        const Cell *c = &cs->v[i];
        if (!many_has(c->label)) continue;
        if (!place && (c->x1 < v->ox || c->y1 < v->oy || c->x0 > v->ox + v->canvas.w / v->zoom || c->y0 > v->oy + v->canvas.h / v->zoom)) continue;
        Contour *q = contour_of(v, c->label);
        if (!q) continue;
        if (place) glow_level(v, &q->o, a, 0.1, LIGHT_CELL, 0); else contour_draw(v, cl, &q, 1, &k);
    }
}

/* the number of the cell and its spots, beside it */
static void card(const Viewer *v, Rect r, const Cells *cs, const Cell *c, int part, double a) {
    char head[96], what[64] = "";
    snprintf(head, sizeof head, "Cell %d", c->label);
    const char *phase = c->phase;
    if (c->bud_area) snprintf(what, sizeof what, "%s%s%s", phase ? phase : "", phase ? " \xc2\xb7 " : "", part == BUD_PART ? "its bud" : "with bud");
    else if (phase) snprintf(what, sizeof what, "%s", phase);
    int bold = FONT_NORMAL | FONT_BOLD, lh = S(18), w = text_width(head, bold) + (*what ? S(10) + text_width(what, FONT_NORMAL) : 0);
    for (int k = 0; k < cs->channels; k++) w = MAX(w, S(14) + text_width(cs->channel[k].name, FONT_NORMAL) + S(48));
    char flag[80];
    snprintf(flag, sizeof flag, "%s", c->flag ? c->flag : "");
    if (*flag) w = MAX(w, text_width(flag, FONT_NORMAL));
    if (c->check) w = MAX(w, text_width(c->check, FONT_SMALL));
    bool back = focus.a > 0 && c->label == focus.label;      /* how to leave the focus */
    static const char way[] = "Esc: show all cells again";
    if (back) w = MAX(w, text_width(way, FONT_SMALL));
    w += S(20);
    int h = S(12) + lh * (1 + cs->channels + (*flag != 0) + (c->check != NULL) + back);
    double k = v->zoom;
    int left = (int)(r.x + (c->x0 - v->ox) * k), right = (int)(r.x + (c->x1 - v->ox) * k), y = (int)(r.y + (c->y0 - v->oy) * k);
    if (place) {                                           /* beside the box around the cell as it is seen */
        double x0 = 1e9, x1 = -1e9, y0 = 1e9;
        for (int i = 0; i < 8; i++) {
            double x, yy;
            place(i & 1 ? c->x1 : c->x0, i & 2 ? c->y1 : c->y0, i >> 2, &x, &yy);
            x0 = MIN(x0, x); x1 = MAX(x1, x); y0 = MIN(y0, yy);
        }
        left = (int)x0; right = (int)x1; y = (int)y0;
    }
    int x = right + S(14);
    if (x + w > r.x + r.w - S(6)) x = left - S(14) - w >= r.x + S(6) ? left - S(14) - w : r.x + r.w - S(6) - w;
    y = CLAMP(y, r.y + S(6), MAX(r.y + r.h - S(6) - h, r.y + S(6)));
    Rect b = rect(x, y, w, h);
    draw_round(b, S(7), color_alpha(0xe61b1e24, a));
    draw_round_frame(b, S(7), 1, color_alpha(T.border_strong, a * 0.8));
    Rect in = rect(b.x + S(10), b.y + S(6), b.w - S(20), b.h - S(12)), row = cut_top(&in, lh);
    draw_text_in(row, head, bold, color_alpha(T.text, a), ALIGN_LEFT);
    if (*what) draw_text_in(row, what, FONT_NORMAL, color_alpha(T.text_dim, a), ALIGN_RIGHT);
    for (int i = 0; i < cs->channels; i++) {
        row = cut_top(&in, lh);
        char t[24];
        snprintf(t, sizeof t, "%d", c->spots[i]);
        draw_disc(row.x + S(4), row.y + row.h / 2.0, 3.4 * ui_scale, color_alpha(cs->channel[i].color, a));
        draw_text_in(rect(row.x + S(14), row.y, row.w - S(14), row.h), cs->channel[i].name, FONT_NORMAL, color_alpha(T.text_dim, a), ALIGN_LEFT);
        draw_text_in(row, t, FONT_NORMAL, color_alpha(T.text, a), ALIGN_RIGHT);
    }
    if (*flag) draw_text_in(cut_top(&in, lh), flag, FONT_NORMAL, color_alpha(c->flag_color, a), ALIGN_LEFT);
    if (c->check) draw_text_in(cut_top(&in, lh), c->check, FONT_SMALL, color_alpha(T.text_dim, a), ALIGN_LEFT);
    if (back) draw_text_in(cut_top(&in, lh), way, FONT_SMALL, color_alpha(T.text_off, a), ALIGN_LEFT);
}

void cells_canvas(Viewer *v, Rect r, bool hover, bool beside, i32 y, i32 x) {
    double dt = CLAMP(ui_time() - lights_t, 0, 1 / 20.0);
    lights_t = ui_time();
    for (int i = 0; i < COUNT(light); i++) light[i].want = 0;
    Layer *cl = mask(v, CELLS, I32);
    if (!cl) { asked = 0; many.a = 0; if (card_label || chosen) cells_forget(); return; }
    bool shown = cl->visible && cl->opacity > 0, from_list = asked != 0;
    i32 label = asked;
    int part = WHOLE;
    asked = 0;
    if (!label && hover && shown) {
        label = viewer_label_at(cl, 0, y, x);
        Layer *bl = buds_like(v, cl);
        if (label && bl) part = viewer_label_at(bl, 0, y, x) == 1 ? BUD_PART : MOTHER;
    }
    const Cells *cs = label > 0 || chosen ? cells_of_view(v) : NULL;
    const Cell *under = cell_find(cs, label);
    if (hovered != (under ? label : 0)) { hovered = under ? label : 0; ui_moving(); }
    if (under) light_cell(v, cs, label, part, 1);
    double pulse = chosen ? ui_since(chosen_since + 0.18, 0.9) : 1;
    if (chosen && !cell_find(cs, chosen)) chosen = 0;
    if (chosen) light_cell(v, cs, chosen, WHOLE, 0.75);
    clip_push(r);
    focus_step(v, shown);
    many_step(v, shown);
    cells_dim(v, r);
    many_draw(v);
    /* the line between a mother and her bud lights up with them */
    Layer *links = under && under->bud_area ? viewer_find(v, LINKS) : NULL;
    for (int i = 0; links && i < links->shapes.n; i++) {
        const VShape *s = &links->shapes.v[i];
        if (s->kind != SHAPE_LINE || viewer_label_at(cl, 0, (int)(s->y1 + 0.5f), (int)(s->x1 + 0.5f)) != label) continue;
        float xy[4] = { s->x0 + 0.5f, s->y0 + 0.5f, s->x1 + 0.5f, s->y1 + 0.5f };
        int end = 2;
        glow_draw(v, &(Outline){ xy, 2, 0, &end, 1, 0, true }, 0.9, 0.5, LIGHT_BUD);
    }
    for (int i = 0; i < COUNT(light); i++) {
        Light *l = &light[i];
        if (!l->label) continue;
        if (!ui_motion) l->a = l->want;
        else if (l->a < l->want) l->a = MIN(l->want, l->a + dt / 0.10);
        else l->a = MAX(l->want, l->a - dt / 0.16);
        if (l->a != l->want) ui_moving();
        double p = l->label == chosen && pulse > 0 && pulse < 1 ? sin(pulse * 3.14159265) : 0;
        glow_draw(v, &l->o, MIN(l->a + 0.4 * p, 1), 1.6 * p, l->c);
        if (l->a <= 0 && l->want <= 0) { outline_free(&l->o); l->label = 0; }
    }
    for (int i = 0; i < COUNT(flash); i++) {
        if (!flash[i].since) continue;
        double t = ui_since(flash[i].since, 1.3);
        if (t >= 1) { outline_free(&flash[i].o); flash[i].since = 0; continue; }
        double a = t < 0.35 ? 1 : 1 - (t - 0.35) / 0.65;
        glow_draw(v, &flash[i].o, a * a, 1.4 * (1 - ui_smooth(t)), flash[i].c);
    }
    /* the card waits a moment, so that it does not flicker while the mouse crosses the image; from cell to cell it is there at once */
    if (label != card_label) {
        if (!(card_label && ui_time() - card_seen < 0.25)) card_since = ui_time() + 0.12;
        card_label = under ? label : 0;
    }
    if (under && !from_list && beside && v->tool != TOOL_LINE) {      /* while drawing links it would cover the cell the line goes to */
        double wait = card_since - ui_time(), a = wait > 0 ? 0 : ui_since(card_since, 0.1);
        if (wait > 0) ui_wake_in(wait);
        else { card(v, r, cs, under, part, a); card_seen = ui_time(); }
    } else if (!under && focus.a > 0 && focus.label == chosen && beside) {      /* the cell in focus keeps its card */
        const Cell *c = cell_find(cs, chosen);
        if (c && c->x1 > v->ox && c->y1 > v->oy && c->x0 < v->ox + r.w / v->zoom && c->y0 < v->oy + r.h / v->zoom) card(v, r, cs, c, WHOLE, ui_smooth(focus.a));
    }
    clip_pop();
}
bool cells_mark_3d(Viewer *v, i32 label, i32 other, Color c, double alpha, void (*at)(double x, double y, double level, double *sx, double *sy)) {
    place = at;
    bool done = cells_mark(v, label, other, c, alpha);
    place = NULL;
    return done;
}
void cells_canvas_3d(Viewer *v, Rect r, bool hover, bool beside, i32 y, i32 x, void (*at)(double x, double y, double level, double *sx, double *sy)) {
    place = at;
    cells_canvas(v, r, hover, beside, y, x);
    place = NULL;
}
