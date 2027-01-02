/* snake.c - the break (see snake.h): Snake on the image that is open, or Photobleach (bleach.c), which gets its picture from here.

   The rules are in snake_rules.c. Here: the image becomes the field (its cells stay as they are, the rest steps back), the
   snake is drawn in the green of the logo and carries a dot in the colour of every cell it ate. The game works on its own copy
   of the picture and the masks: nothing of the image or the results is touched, and steps 1-3 go on below it. Without cells on
   screen it is played on the cells of the example image that the start-up animation brings along (intro.c). */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "snake.h"
#include "snake_rules.h"
#include "bleach.h"
#include "cells.h"
#include "intro.h"

enum { SNAKE, BLEACH };                                    /* the two games; the last one that was played comes back */
typedef struct { double zoom, x, y; } Map;                 /* picture pixel p lies at x + p * zoom in the window */
typedef struct { Color color; int x0, y0, x1, y1, dx, dy, spots; double cx, cy; float alive; double since; bool back; } Food;      /* box and middle in pixels of the image; dx, dy: how far the cell lies from its own place (in pixels of the small picture); since: when it began to go (or to come back), 0: at rest */
static struct {
    int game;                                              /* SNAKE or BLEACH */
    bool bare;                                             /* the cells are not at their places (Photobleach moves them) */
    bool on, wanted, example, ran;                         /* ran: steps 1-3 were at work during this break */
    double turned;                                         /* when the break began or ended */
    int state;
    Snake s;
    double last, over;                                     /* the time of the last step; of the end */
    long steps;
    struct { Color *v; int n, cap; } dots;                 /* of the tiles the snake grew, in the order in which they came */
    struct { long born; } lump[24]; int lumps;             /* what it just swallowed */
    struct { int food; double at, x, y; } pop[12]; int pops;      /* eaten a moment ago: when, and the middle in pixels of the image */
    int best; bool record, full;                            /* full: the snake fills the whole field, the perfect end */
    double praise;                                         /* all cells were eaten */
    Food *food; int foods;
    int *gain; double most;                                /* tenths of a tile per cell; for the cell with the most spots: how many tiles */
    double refill;                                         /* all cells are eaten: they come back at this time. 0: no */
    /* the picture, k x k pixels of the image in one */
    int w, h, k, pw, ph;
    u32 *shown, *back, *cell, *now;                        /* as the program shows it; without cells; the cells; what the game shows now */
    u32 *cell0; i32 *of0; u8 *cover0;                      /* the next three with every cell at its own place */
    i32 *of; u8 *cover;                                    /* whose cell it is (number in food + 1) and how much of the pixel it covers */
    Map from;                                              /* where the image was in the window */
    const Viewer *viewer; long emptied;
    u32 *old; Rect old_r;                                  /* the window before, when the game does not start from the open image */
    /* the field at the size of the window, so that a frame only has to copy it */
    u32 *still; Rect still_r;
    Rect canvas;
} G;

double snake_share(void) {
    double t = ui_smooth(ui_since(G.turned, 0.4));
    return G.on ? t : G.turned ? 1 - t : 0;
}

/* ================================================================================== the picture */
typedef struct { const u32 *look, *shown; const i32 *of; double lum; float *grid; } MakeJob;
enum { COARSE = 24 };
static void make_row(void *ctx, int y) {
    const MakeJob *j = ctx;
    int k = G.k, w = G.w;
    for (int x = 0; x < G.pw; x++) {
        int c[3] = {0}, b[3] = {0}, f[3] = {0}, in = 0, n = 0;
        i32 who = 0;
        for (int yy = y * k; yy < y * k + k; yy++) for (int xx = x * k; xx < x * k + k; xx++) {
            size_t i = (size_t)yy * (size_t)w + (size_t)xx;
            u32 p = j->look[i], q = j->shown[i];
            int r = (int)(p >> 16 & 255), g = (int)(p >> 8 & 255), l = (int)(p & 255);
            f[0] += (int)(q >> 16 & 255); f[1] += (int)(q >> 8 & 255); f[2] += (int)(q & 255);
            n++;
            i32 o = j->of[i];
            if (!o) { b[0] += r; b[1] += g; b[2] += l; continue; }
            bool edge = (xx > 0 && j->of[i - 1] != o) || (xx + 1 < w && j->of[i + 1] != o) || (yy > 0 && j->of[i - (size_t)w] != o) || (yy + 1 < G.h && j->of[i + (size_t)w] != o);
            Color t = G.food[o - 1].color;
            int m = edge ? 170 : 26;
            c[0] += (MIN(r * 5 / 4, 255) * (256 - m) + (int)(t >> 16 & 255) * m) >> 8;
            c[1] += (MIN(g * 5 / 4, 255) * (256 - m) + (int)(t >> 8 & 255) * m) >> 8;
            c[2] += (MIN(l * 5 / 4, 255) * (256 - m) + (int)(t & 255) * m) >> 8;
            in++; who = o;
        }
        size_t i = (size_t)y * (size_t)G.pw + (size_t)x;
        G.of0[i] = who; G.cover0[i] = (u8)(in * 255 / n);
        G.shown[i] = (u32)(f[0] / n) << 16 | (u32)(f[1] / n) << 8 | (u32)(f[2] / n);
        G.cell0[i] = in ? (u32)(c[0] / in) << 16 | (u32)(c[1] / in) << 8 | (u32)(c[2] / in) : 0;
        G.back[i] = n > in ? (u32)((b[0] + b[1] + b[2]) / (3 * (n - in))) : 0;       /* only its brightness, for now */
    }
}
/* the ground: what is no cell, dark and without colour; below the cells the brightness of what is around them */
static void back_row(void *ctx, int y) {
    const MakeJob *j = ctx;
    int reach = 6 / G.k + 1;
    double gy = CLAMP((y + 0.5) / G.ph * COARSE - 0.5, 0, COARSE - 1);
    int y0 = (int)gy, y1 = MIN(y0 + 1, COARSE - 1);
    for (int x = 0; x < G.pw; x++) {
        int sum = 0, n = 0;
        for (int d = -reach; d <= reach; d++) {            /* near a cell? a cross is enough */
            if (x + d >= 0 && x + d < G.pw) { sum += G.cover0[(size_t)y * (size_t)G.pw + (size_t)(x + d)]; n++; }
            if (y + d >= 0 && y + d < G.ph) { sum += G.cover0[(size_t)(y + d) * (size_t)G.pw + (size_t)x]; n++; }
        }
        double near = MIN(4.0 * sum / (255.0 * n), 1), gx = CLAMP((x + 0.5) / G.pw * COARSE - 0.5, 0, COARSE - 1);
        int x0 = (int)gx, x1 = MIN(x0 + 1, COARSE - 1);
        double a = j->grid[y0 * COARSE + x0] * (1 - gx + x0) + j->grid[y0 * COARSE + x1] * (gx - x0), b = j->grid[y1 * COARSE + x0] * (1 - gx + x0) + j->grid[y1 * COARSE + x1] * (gx - x0);
        size_t i = (size_t)y * (size_t)G.pw + (size_t)x;
        double l = (a * (1 - gy + y0) + b * (gy - y0)) * near + (G.now[i] & 255) * (1 - near);
        l *= 0.24;
        /* the tiles, just visible */
        int tx = (int)((i64)x * G.s.cols / G.pw), ty = (int)((i64)y * G.s.rows / G.ph);
        l += (tx + ty) & 1 ? 5 : 0;
        G.back[i] = (u32)MIN(8 + l * 0.86, 255) << 16 | (u32)MIN(10 + l * 0.94, 255) << 8 | (u32)MIN(14 + l * 1.1, 255);
    }
}
static u32 mix(u32 a, u32 b, u32 t) {                      /* t: 0..256 */
    return (((a & 0xff00ff) * (256 - t) + (b & 0xff00ff) * t) >> 8 & 0xff00ff) | (((a & 0x00ff00) * (256 - t) + (b & 0x00ff00) * t) >> 8 & 0x00ff00);
}
typedef struct { int x0, x1, y0; } PutJob;
static void put_row(void *ctx, int band) {
    const PutJob *j = ctx;
    size_t row = (size_t)(j->y0 + band) * (size_t)G.pw;
    for (int x = j->x0; x < j->x1; x++) {
        size_t i = row + (size_t)x;
        float a = G.of[i] ? G.food[G.of[i] - 1].alive * G.cover[i] / 255.f : 0;
        G.now[i] = a > 0 ? mix(G.back[i], G.cell[i], (u32)(a * 256)) : G.back[i];
    }
}
static void put_cells(int x0, int y0, int x1, int y1) {    /* in pixels of the small picture */
    PutJob j = { MAX(x0, 0), MIN(x1, G.pw), MAX(y0, 0) };
    if (MIN(y1, G.ph) > j.y0 && j.x1 > j.x0) parallel_draw(MIN(y1, G.ph) - j.y0, put_row, &j);
}
typedef struct { u32 *px; int pw, ox, oy; Rect r; Map m; u32 share; } BlitJob;      /* window pixel x, y goes to px[(y - oy) * pw + x - ox] */
static u32 sample(const u32 *p, int x0, int y0, u32 fx, u32 fy) {
    int x1 = MIN(x0 + 1, G.pw - 1), y1 = MIN(y0 + 1, G.ph - 1);
    const u32 *a = p + (size_t)y0 * (size_t)G.pw, *b = p + (size_t)y1 * (size_t)G.pw;
    return mix(mix(a[x0], a[x1], fx), mix(b[x0], b[x1], fx), fy);
}
static void blit_row(void *ctx, int band) {
    const BlitJob *j = ctx;
    int y = j->r.y + band;
    u32 *out = j->px + (size_t)(y - j->oy) * (size_t)j->pw - j->ox;
    double v = (y + 0.5 - j->m.y) / j->m.zoom;
    bool in = v >= 0 && v < G.ph * G.k;
    double sy = CLAMP(v / G.k - 0.5, 0, G.ph - 1);
    for (int x = j->r.x; x < j->r.x + j->r.w; x++) {
        double u = (x + 0.5 - j->m.x) / j->m.zoom;
        if (!in || u < 0 || u >= G.pw * G.k) { out[x] = T.canvas & 0xffffff; continue; }
        double sx = CLAMP(u / G.k - 0.5, 0, G.pw - 1);
        int x0 = (int)sx, y0 = (int)sy;
        u32 fx = (u32)((sx - x0) * 256), fy = (u32)((sy - y0) * 256), c = sample(G.now, x0, y0, fx, fy);
        if (j->share < 256) c = mix(sample(G.shown, x0, y0, fx, fy), c, j->share);
        out[x] = c;
    }
}

static void pictures_free(void) {
    bleach_end();
    mem_free(G.shown); mem_free(G.back); mem_free(G.cell); mem_free(G.now); mem_free(G.of); mem_free(G.cover); mem_free(G.still); mem_free(G.old); mem_free(G.food);
    mem_free(G.cell0); mem_free(G.of0); mem_free(G.cover0); mem_free(G.gain);
    G.cell0 = NULL; G.of0 = NULL; G.cover0 = NULL; G.gain = NULL;
    G.shown = G.back = G.cell = G.now = G.still = G.old = NULL; G.of = NULL; G.cover = NULL; G.food = NULL; G.foods = 0;
    snake_free(&G.s);
}
static Map fit_in(Rect r) {
    double m = 12 * ui_scale, z = MAX(MIN((r.w - 2 * m) / G.w, (r.h - 2 * m) / G.h), 1e-3);
    return (Map){ z, floor(r.x + (r.w - z * G.w) / 2), floor(r.y + (r.h - z * G.h) / 2) };
}
static int by_size(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void begin(void);

/* ================================================================================== where the cells lie, and what they give */
static Rect small_box(const Food *f) { int x0 = f->x0 / G.k, y0 = f->y0 / G.k; return rect(x0, y0, MIN((f->x1 - 1) / G.k + 1, G.pw) - x0, MIN((f->y1 - 1) / G.k + 1, G.ph) - y0); }
/* puts every cell dx, dy away from its own place; returns the tiles on which each can be eaten: those of which it covers a third,
   and the one with its middle */
static Bite *put_places(int *n) {
    size_t all = (size_t)G.pw * (size_t)G.ph;
    memset(G.of, 0, all * sizeof *G.of); memset(G.cover, 0, all);
    int cols = G.s.cols, rows = G.s.rows;
    struct { Bite *v; int n, cap; } bites = {0};
    for (int i = 0; i < G.foods; i++) {
        const Food *f = &G.food[i];
        Rect b = small_box(f);
        if (b.w <= 0 || b.h <= 0) continue;
        int ta = (b.x + f->dx) * cols / G.pw, tb = (b.x + f->dx + b.w - 1) * cols / G.pw, tc = (b.y + f->dy) * rows / G.ph, td = (b.y + f->dy + b.h - 1) * rows / G.ph, tw = tb - ta + 1;
        int *count = NEW(int, (size_t)tw * (size_t)(td - tc + 1));
        for (int y = b.y; y < b.y + b.h; y++) for (int x = b.x; x < b.x + b.w; x++) {
            size_t from = (size_t)y * (size_t)G.pw + (size_t)x, to = (size_t)(y + f->dy) * (size_t)G.pw + (size_t)(x + f->dx);
            if (G.of0[from] != i + 1) continue;
            G.of[to] = i + 1; G.cover[to] = G.cover0[from]; G.cell[to] = G.cell0[from];
            count[((y + f->dy) * rows / G.ph - tc) * tw + (x + f->dx) * cols / G.pw - ta] += G.cover0[from];
        }
        int mx = CLAMP((int)((f->cx / G.k + f->dx) * cols / G.pw), ta, tb), my = CLAMP((int)((f->cy / G.k + f->dy) * rows / G.ph), tc, td);
        for (int ty = tc; ty <= td; ty++) for (int tx = ta; tx <= tb; tx++)
            if ((tx == mx && ty == my) || 3.0 * count[(ty - tc) * tw + tx - ta] >= 255.0 * G.pw / cols * G.ph / rows) PUSH(bites, ((Bite){ ty * cols + tx, i }));
        mem_free(count);
    }
    *n = bites.n;
    return bites.v;
}
static u32 dice(void) { static u64 x; if (!x) x = (u64)(now() * 1e6) | 1; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return (u32)(x >> 32); }
/* new places by chance: inside the walls, not on each other and not on the snake or right before its head. The large cells choose
   first. A cell for which no room is found lies where it is least in the way */
static int by_box(const void *a, const void *b) {
    const Food *f = &G.food[*(const int *)a], *g = &G.food[*(const int *)b];
    int x = (f->x1 - f->x0) * (f->y1 - f->y0), y = (g->x1 - g->x0) * (g->y1 - g->y0);
    return x != y ? (x < y) - (x > y) : *(const int *)a - *(const int *)b;
}
static void scatter(void) {
    enum { STEP = 4 };                                     /* room is looked for in squares of 4 x 4 pixels */
    int w = G.pw / STEP + 1, h = G.ph / STEP + 1;
    u8 *full = NEW(u8, (size_t)w * (size_t)h);
    const Snake *s = &G.s;
    for (int i = 0; i < s->n + 4; i++) {
        Tile t = i < s->n ? s->body[i] : (Tile){ s->body[0].x + s->dx * (i - s->n + 1), s->body[0].y + s->dy * (i - s->n + 1) };
        if (t.x < 0 || t.y < 0 || t.x >= s->cols || t.y >= s->rows) continue;
        for (int y = t.y * G.ph / s->rows / STEP; y <= ((t.y + 1) * G.ph / s->rows - 1) / STEP; y++)
            for (int x = t.x * G.pw / s->cols / STEP; x <= ((t.x + 1) * G.pw / s->cols - 1) / STEP; x++) full[y * w + x] = 1;
    }
    int *order = NEW(int, (size_t)G.foods + 1);
    for (int i = 0; i < G.foods; i++) order[i] = i;
    qsort(order, (size_t)G.foods, sizeof(int), by_box);
    struct { int *v; int n, cap; } own = {0};              /* some of the pixels of the cell: x, y in its box */
    for (int k = 0; k < G.foods; k++) {
        Food *f = &G.food[order[k]];
        Rect b = small_box(f);
        if (b.w <= 0 || b.h <= 0) continue;
        own.n = 0;
        for (int y = 0; y < b.h; y += STEP / 2) for (int x = 0; x < b.w; x += STEP / 2)
            if (G.of0[(size_t)(b.y + y) * (size_t)G.pw + (size_t)(b.x + x)] == order[k] + 1) { PUSH(own, x); PUSH(own, y); }
        int best = 1 << 30, bx = b.x, by = b.y;
        for (int go = 0; go < 300 && best; go++) {
            int x = (int)(dice() % (u32)(G.pw - b.w + 1)), y = (int)(dice() % (u32)(G.ph - b.h + 1)), hits = 0;
            for (int i = 0; i < own.n && hits < best; i += 2) hits += full[(y + own.v[i + 1]) / STEP * w + (x + own.v[i]) / STEP];
            if (hits < best) { best = hits; bx = x; by = y; }
        }
        for (int i = 0; i < own.n; i += 2) full[(by + own.v[i + 1]) / STEP * w + (bx + own.v[i]) / STEP] = 1;
        f->dx = bx - b.x; f->dy = by - b.y;
    }
    mem_free(own.v); mem_free(order); mem_free(full);
}
/* A cell without spots makes the snake one tile longer, the cell with the most spots `most` tiles, the others in between by their
   number of spots. While it grows its tail stands still, so most follows from the way between two cells, about sqrt(tiles / cells)
   steps: on average a cell gives 0.45 of that, and the tail moves on about half of the steps. Never above 5 or below 1.5. */
static void weigh(int tiles) {
    int top = 0;
    double sum = 0;
    for (int i = 0; i < G.foods; i++) top = MAX(top, G.food[i].spots);
    for (int i = 0; i < G.foods; i++) sum += top ? (double)G.food[i].spots / top : 0;
    G.most = top ? CLAMP(1 + (0.45 * sqrt((double)tiles / G.foods) - 1) * G.foods / sum, 1.5, 5) : 1;
    G.gain = NEW(int, (size_t)G.foods + 1);
    for (int i = 0; i < G.foods; i++) G.gain[i] = (int)(10 + (top ? 10 * (G.most - 1) * G.food[i].spots / top : 0) + 0.5);
}

/* copies the open image (or the cells of the example) and lays the tiles over it */
static void take_image(Rect window) {
    pictures_free();
    Viewer *v = A.viewer;
    const Cells *c = v->w > 0 ? cells_of_view(v) : NULL;
    G.example = !c || !c->n;
    u32 *look, *shown;
    i32 *of;
    int known[64] = {0};
    struct { double *v; int n, cap; } size = {0};
    if (G.example) {
        G.w = G.h = INTRO_FIELD;
        size_t n = (size_t)G.w * (size_t)G.h;
        look = NEW(u32, n); of = NEW(i32, n); shown = look;
        G.foods = intro_field(look, of, known);
    } else {
        G.w = v->w; G.h = v->h;
        size_t n = (size_t)G.w * (size_t)G.h;
        look = NEW(u32, n); of = NEW(i32, n); shown = NEW(u32, n);
        viewer_picture(v, look, false); viewer_picture(v, shown, true);
        const Layer *l = viewer_find(v, "DIC masks");
        for (int y = 0; y < G.h; y++) for (int x = 0; x < G.w; x++) {
            i32 label = viewer_label_at(l, 0, y, x);
            if (label > 0 && label <= c->top && c->at[label] >= 0) of[(size_t)y * (size_t)G.w + (size_t)x] = c->at[label] + 1;
        }
        G.foods = c->n;
    }
    G.viewer = v; G.emptied = v->emptied;
    G.food = NEW(Food, (size_t)G.foods + 1);
    i64 *sum = NEW(i64, 3 * ((size_t)G.foods + 1));
    for (int i = 0; i < G.foods; i++) G.food[i] = (Food){ .color = viewer_label_color(G.example ? i + 1 : c->v[i].label), .x0 = G.w, .y0 = G.h, .alive = 1 };
    for (int i = 0; i < G.foods; i++) {
        if (G.example) { G.food[i].spots = known[i]; continue; }
        for (int q = 0; q < c->channels; q++) G.food[i].spots += c->v[i].spots[q];
    }
    for (int y = 0; y < G.h; y++) for (int x = 0; x < G.w; x++) {
        i32 o = of[(size_t)y * (size_t)G.w + (size_t)x];
        if (!o) continue;
        Food *f = &G.food[o - 1];
        f->x0 = MIN(f->x0, x); f->x1 = MAX(f->x1, x + 1); f->y0 = MIN(f->y0, y); f->y1 = MAX(f->y1, y + 1);
        sum[3 * (o - 1)]++; sum[3 * (o - 1) + 1] += x; sum[3 * (o - 1) + 2] += y;
    }
    for (int i = 0; i < G.foods; i++) {
        i64 n = MAX(sum[3 * i], 1);
        G.food[i].cx = (double)sum[3 * i + 1] / (double)n + 0.5; G.food[i].cy = (double)sum[3 * i + 2] / (double)n + 0.5;
        PUSH(size, sqrt((double)sum[3 * i] * 4 / 3.14159265));
    }
    mem_free(sum);
    /* a tile is a bit smaller than a usual cell, with 20 to 36 of them along the short side */
    qsort(size.v, (size_t)size.n, sizeof(double), by_size);
    double usual = size.n ? size.v[size.n / 2] : 40, side = MIN(G.w, G.h) / CLAMP(floor(MIN(G.w, G.h) / (0.7 * usual) + 0.5), 20, 36);
    mem_free(size.v);
    int cols = CLAMP((int)(G.w / side + 0.5), 10, 120), rows = CLAMP((int)(G.h / side + 0.5), 10, 120);
    G.s.cols = cols; G.s.rows = rows;
    /* the small picture: not smaller than what the window shows */
    G.k = MAX((int)(1 / (1.3 * fit_in(window).zoom)), 1);
    G.pw = G.w / G.k; G.ph = G.h / G.k;
    size_t n = (size_t)G.pw * (size_t)G.ph;
    G.shown = NEW(u32, n); G.back = NEW(u32, n); G.cell0 = NEW(u32, n); G.of0 = NEW(i32, n); G.cover0 = NEW(u8, n); G.cell = NEW(u32, n); G.now = NEW(u32, n); G.of = NEW(i32, n); G.cover = NEW(u8, n);
    MakeJob j = { look, shown, of, 0, NEW(float, COARSE * COARSE) };
    parallel_draw(G.ph, make_row, &j);
    double *light = NEW(double, 2 * COARSE * COARSE), all[2] = {0};
    for (int y = 0; y < G.ph; y++) for (int x = 0; x < G.pw; x++) {
        size_t i = (size_t)y * (size_t)G.pw + (size_t)x;
        if (G.cover0[i]) continue;
        double *q = light + 2 * (y * COARSE / G.ph * COARSE + x * COARSE / G.pw);
        q[0] += G.back[i]; q[1]++; all[0] += G.back[i]; all[1]++;
    }
    for (int i = 0; i < COARSE * COARSE; i++) j.grid[i] = (float)((light[2 * i] + 8 * all[0] / MAX(all[1], 1)) / (light[2 * i + 1] + 8));
    memcpy(G.now, G.back, n * sizeof(u32));
    parallel_draw(G.ph, back_row, &j);
    mem_free(light); mem_free(j.grid);
    if (shown != look) mem_free(shown);
    mem_free(look); mem_free(of);
    weigh(cols * rows);
    begin();
}

/* ================================================================================== the game */
static void new_game(void) {
    for (int i = 0; i < G.foods; i++) { Food *f = &G.food[i]; f->alive = 1; f->since = 0; f->dx = f->dy = 0; }      /* the first round: every cell where it is in the image */
    int n;
    Bite *b = put_places(&n);
    snake_start(&G.s, G.s.cols, G.s.rows, G.foods, G.gain, b, n);
    mem_free(b);
    put_cells(0, 0, G.pw, G.ph);
    G.still_r.w = 0;
    G.dots.n = G.lumps = G.pops = 0; G.steps = 0; G.praise = G.refill = 0; G.record = G.full = false; G.state = READY;
}
/* the game that is chosen, from the start */
static void begin(void) {
    new_game();                                            /* for Photobleach too: it puts every cell at its place */
    G.bare = false;
    if (G.game != BLEACH) { bleach_end(); return; }
    BreakPicture p = { G.pw, G.ph, G.cell0, G.of0, G.cover0 };
    BreakCell *c = NEW(BreakCell, (size_t)G.foods + 1);
    for (int i = 0; i < G.foods; i++) c[i] = (BreakCell){ G.food[i].color, small_box(&G.food[i]), G.food[i].spots };
    bleach_new(&p, c, G.foods);
    mem_free(c);
}
static double pace(void) { return MAX(0.150 * pow(0.992, G.s.score), 0.080); }      /* seconds per step: a little faster with every cell */
static void play(void) { G.state = PLAYING; G.last = now(); ui_refresh(); }
static void end_game(double at) {
    G.state = OVER; G.over = at;
    G.record = G.s.score > G.best && G.s.score > 0;
    if (G.record) { G.best = G.s.score; viewer_setting_set("snake_best", json_int(G.best)); viewer_settings_save(); }
}
static void step(double at) {
    Snake *s = &G.s;
    G.steps++;
    if (!snake_step(s)) { end_game(at); return; }
    for (int i = 0; i < s->n_ate; i++) {
        Food *f = &G.food[s->ate[i]];
        for (int k = 0; k < s->tiles[i]; k++) PUSH(G.dots, f->color);
        f->since = at + 0.35 * pace(); f->back = false;      /* when the mouth is there */
        if (G.pops == COUNT(G.pop)) memmove(G.pop, G.pop + 1, sizeof G.pop[0] * (size_t)--G.pops);
        G.pop[G.pops].food = s->ate[i]; G.pop[G.pops].at = f->since; G.pop[G.pops].x = f->cx + f->dx * G.k; G.pop[G.pops++].y = f->cy + f->dy * G.k;
    }
    if (s->n_ate) {
        if (G.lumps == COUNT(G.lump)) memmove(G.lump, G.lump + 1, sizeof G.lump[0] * (size_t)--G.lumps);
        G.lump[G.lumps++].born = G.steps;
    }
    if (s->n == s->cols * s->rows) { G.full = true; end_game(at); return; }
    if (G.foods && !s->remain && !G.refill) { G.praise = at; G.refill = at + 0.4; }      /* the last one is swallowed first */
}
static void next_round(void) {
    scatter();
    int n;
    Bite *b = put_places(&n);
    snake_refill(&G.s, b, n);
    mem_free(b);
    for (int i = 0; i < G.foods; i++) { Food *f = &G.food[i]; f->alive = 0; f->back = true; f->since = now() + 0.6 * i / G.foods; }
    put_cells(0, 0, G.pw, G.ph);
    G.still_r.w = 0; G.refill = 0;
}
static void advance(void) {
    double t = now();
    if (G.state != PLAYING) return;
    if (dialog_open()) { G.state = PAUSED; return; }
    if (t - G.last > 0.6) G.last = t - pace();              /* the window stood still: no leap */
    if (G.refill && t >= G.refill) next_round();
    while (G.state == PLAYING && t - G.last >= pace()) { G.last += pace(); step(G.last); }
}

/* ================================================================================== drawing */
static Map G_map;                                          /* of this frame */
static double wx(double tile) { return G_map.x + tile * G.w / G.s.cols * G_map.zoom; }
static double wy(double tile) { return G_map.y + tile * G.h / G.s.rows * G_map.zoom; }

/* cells that are going or coming back; true: one of them is under way */
static bool fade_cells(bool still) {
    double t = now();
    bool moves = false;
    for (int i = 0; i < G.foods; i++) {
        Food *f = &G.food[i];
        if (!f->since) continue;
        double a = ui_motion ? CLAMP((t - f->since) / (f->back ? 0.4 : 0.14), 0, 1) : 1;
        float was = f->alive;
        if (f->back) { if (a > 0) f->alive = (float)MAX(ui_smooth(a), f->alive); } else f->alive = (float)(1 - a);
        if (a >= 1) f->since = 0;
        moves = true;
        if (was == f->alive) continue;
        int x0 = f->x0 / G.k + f->dx - 1, y0 = f->y0 / G.k + f->dy - 1, x1 = f->x1 / G.k + f->dx + 2, y1 = f->y1 / G.k + f->dy + 2;
        put_cells(x0, y0, x1, y1);
        if (!still || !G.still_r.w) continue;
        Rect r = rect((int)floor(G_map.x + x0 * G.k * G_map.zoom) - 1, (int)floor(G_map.y + y0 * G.k * G_map.zoom) - 1, 0, 0);
        r.w = (int)ceil((x1 - x0) * G.k * G_map.zoom) + 3; r.h = (int)ceil((y1 - y0) * G.k * G_map.zoom) + 3;
        r = rect_and(r, G.still_r);
        BlitJob j = { G.still, G.still_r.w, G.still_r.x, G.still_r.y, r, G_map, 256 };
        if (r.w > 0 && r.h > 0) parallel_draw(r.h, blit_row, &j);
    }
    return moves;
}

/* the body is gathered as the depth below its surface, then lit as one round shape */
static float *depth;
static int depth_cap;
static void tube(Rect c, double x0, double y0, double r0, double x1, double y1, double r1, double reach, int box[4]) {
    double R = MAX(r0, r1) + reach;
    int ax = MAX((int)floor(MIN(x0, x1) - R) - c.x, 0), bx = MIN((int)ceil(MAX(x0, x1) + R) - c.x, c.w - 1);
    int ay = MAX((int)floor(MIN(y0, y1) - R) - c.y, 0), by = MIN((int)ceil(MAX(y0, y1) + R) - c.y, c.h - 1);
    if (ax > bx || ay > by) return;
    box[0] = MIN(box[0], ax); box[1] = MIN(box[1], ay); box[2] = MAX(box[2], bx + 1); box[3] = MAX(box[3], by + 1);
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0), len2 = dx * dx + dy * dy, inv = len2 > 0 ? 1 / len2 : 0, r = (float)(r0 + reach), more = (float)(r1 - r0);
    for (int y = ay; y <= by; y++) {
        float *d = depth + (size_t)y * (size_t)c.w, fy = (float)(c.y + y + 0.5 - y0), left = (float)(c.x + 0.5 - x0);
        for (int x = ax; x <= bx; x++) {
            float fx = left + (float)x, t = CLAMP((fx * dx + fy * dy) * inv, 0.f, 1.f), ex = fx - t * dx, ey = fy - t * dy;
            float in = r + more * t - sqrtf(ex * ex + ey * ey);      /* > 0: within reach */
            if (in > d[x]) d[x] = in;
        }
    }
}
typedef struct { Rect c; int x0, x1, y0, y1; u32 *px; int pw; const u32 *ramp; float reach, scale, alpha; } LightJob;
enum { LIGHT_ROWS = 32 };
static void light_rows(void *ctx, int band) {
    const LightJob *j = ctx;
    int from = j->y0 + band * LIGHT_ROWS, to = MIN(from + LIGHT_ROWS, j->y1);
    for (int y = from; y < to; y++) {
        float *d = depth + (size_t)y * (size_t)j->c.w;
        u32 *o = j->px + (size_t)(j->c.y + y) * (size_t)j->pw + j->c.x;
        for (int x = j->x0; x < j->x1; x++) {
            if (d[x] <= 0) continue;
            float in = d[x] - j->reach, cover = CLAMP(in + 0.5f, 0.f, 1.f);
            if (cover < 1) o[x] = mix(o[x], 0, (u32)(110 * j->alpha * MIN(d[x] / j->reach, 1.f)));      /* a soft shadow around it */
            if (cover > 0) o[x] = mix(o[x], j->ramp[(int)CLAMP(in * j->scale, 0.f, 256.f)], (u32)(cover * j->alpha * 256));
            d[x] = 0;
        }
    }
}
static double progress;                                     /* of the step that is under way: 0..1 */
static double thick(double index, double r) {              /* of the body, index tiles behind the head */
    double tail = G.s.n - 1 - index, f = 1 - 0.45 * CLAMP(1 - tail / 2.5, 0, 1);
    for (int i = 0; i < G.lumps; i++) {
        double at = (double)(G.steps - G.lump[i].born) + progress, d = index - at;
        if (fabs(d) < 1.6 && at < 40 && G.state == PLAYING && ui_motion) f += 0.26 * exp(-at / 9) * exp(-d * d * 2.2);
    }
    return r * f;
}
static void draw_snake(Rect c, double alpha) {
    const Snake *s = &G.s;
    double t = now(), p = G.state == PLAYING && ui_motion ? CLAMP((t - G.last) / pace(), 0, 1) : 1;
    progress = p;
    double tile = G.w * G_map.zoom / s->cols, r = 0.37 * tile, reach = 3 * ui_scale;
    c = rect_and(c, clip_now());
    if (c.w <= 0 || c.h <= 0) return;
    if (depth_cap < c.w * c.h) { mem_free(depth); depth_cap = c.w * c.h; depth = NEW(float, depth_cap); }      /* always left empty */
    int box[4] = { c.w, c.h, 0, 0 };
    /* from the head through the middles of the tiles to the tail; the two ends glide from tile to tile */
#define PLACE(i) Tile to_##i = s->body[i], of_##i = i + 1 < s->n ? s->body[i + 1] : s->left; \
    double x_##i = wx(of_##i.x + (to_##i.x - of_##i.x) * p + 0.5), y_##i = wy(of_##i.y + (to_##i.y - of_##i.y) * p + 0.5)
    int z = s->n - 1;
    PLACE(0); PLACE(z);
    double x = x_0, y = y_0, at = 0;
    for (int i = 1; i <= s->n; i++) {
        double nx = i < s->n ? wx(s->body[i].x + 0.5) : x_z, ny = i < s->n ? wy(s->body[i].y + 0.5) : y_z, next = i < s->n ? i - 1 + p : z;
        /* straight on and equally thick: the next tiles are drawn with this one */
        while (i < s->n - 1 && fabs(thick(at, r) - r) + fabs(thick(next, r) - r) + fabs(thick(next + 1, r) - r) < 0.02 * r
               && fabs((nx - x) * (wy(s->body[i + 1].y + 0.5) - ny) - (ny - y) * (wx(s->body[i + 1].x + 0.5) - nx)) < 1e-6) {
            i++; nx = wx(s->body[i].x + 0.5); ny = wy(s->body[i].y + 0.5); next = i - 1 + p;
        }
        int pieces = fabs(thick(at, r) - r) + fabs(thick((at + next) / 2, r) - r) + fabs(thick(next, r) - r) < 0.02 * r ? 1 : 3;
        for (int k = 0; k < pieces; k++) {
            double a = (double)k / pieces, b = (k + 1.0) / pieces;
            tube(c, x + (nx - x) * a, y + (ny - y) * a, thick(at + (next - at) * a, r), x + (nx - x) * b, y + (ny - y) * b, thick(at + (next - at) * b, r), reach, box);
        }
        x = nx; y = ny; at = next;
    }
    tube(c, x_0, y_0, 1.16 * r, x_0, y_0, 1.16 * r, reach, box);
    /* the end: it fades to grey and blinks twice */
    double dead = G.state == OVER && !G.full ? ui_motion ? CLAMP((t - G.over) / 0.9, 0, 1) : 1 : 0;
    if (dead > 0 && dead < 1) { alpha *= 0.55 + 0.45 * cos(dead * 4 * 3.14159265); ui_moving(); }
    Color rim = color_mix(0xff0b4a26, 0xff33383f, dead), body = color_mix(0xff1ea650, 0xff6b727c, dead), light = color_mix(0xff7be8a0, 0xffa9b0ba, dead);
    int pw;
    u32 *px = ui_pixels(&pw), ramp[257];
    for (int i = 0; i <= 256; i++) {
        double u = i / 256.0;
        ramp[i] = (u < 0.2 ? color_mix(rim, body, ui_smooth(u / 0.2)) : color_mix(body, light, 0.75 * pow((u - 0.2) / 0.8, 1.6))) & 0xffffff;
    }
    LightJob light_job = { c, box[0], box[2], box[1], box[3], px, pw, ramp, (float)reach, (float)(256 / r), (float)alpha };
    if (box[3] > box[1]) parallel_draw((box[3] - box[1] + LIGHT_ROWS - 1) / LIGHT_ROWS, light_rows, &light_job);
    /* a dot in every tile: its own nucleus first, then the colours of the cells it ate */
    for (int i = z; i > 0; i--) {
        PLACE(i);
        Color col = i < SNAKE_START ? 0xfff7a184 : i - SNAKE_START < G.dots.n ? G.dots.v[i - SNAKE_START] : 0xfff7a184;
        double size = 0.15 * tile * (i == z ? 0.7 : 1);
        draw_disc(x_i, y_i, size + MAX(0.03 * tile, 0.7), color_alpha(0xff0b3a20, 0.55 * alpha));
        draw_disc(x_i, y_i, size, color_alpha(color_mix(col, 0xff6b727c, 0.6 * dead), alpha));
    }
    for (int k = -1; k <= 1; k += 2) {
        double ex = x_0 + s->dx * 0.13 * tile - s->dy * k * 0.17 * tile, ey = y_0 + s->dy * 0.13 * tile + s->dx * k * 0.17 * tile;
        draw_disc(ex, ey, 0.125 * tile, color_alpha(0xffffffff, alpha));
        draw_disc(ex + s->dx * 0.045 * tile, ey + s->dy * 0.045 * tile, 0.065 * tile, color_alpha(0xff101215, alpha));
    }
#undef PLACE
}
void break_card(Rect c, double y, const char *title, const char *text, double alpha) {
    int w = MIN(MAX(text_width(title, FONT_BIG | FONT_BOLD), text_width(text, FONT_NORMAL)) + S(56), c.w - S(20)), h = S(78);
    Rect r = rect(c.x + (c.w - w) / 2, (int)(c.y + (c.h - h) * y), w, h);
    draw_round(r, S(12), color_alpha(0xe61b1e24, alpha));
    draw_round_frame(r, S(12), 1, color_alpha(T.border_strong, alpha));
    draw_text_in(rect(r.x, r.y + S(12), r.w, S(28)), title, FONT_BIG | FONT_BOLD, color_alpha(T.text, alpha), ALIGN_CENTER);
    draw_text_in(rect(r.x, r.y + S(43), r.w, S(22)), text, FONT_NORMAL, color_alpha(T.text_dim, alpha), ALIGN_CENTER);
}
static const char *cells_eaten(int n) { static char t[48]; snprintf(t, sizeof t, n == 1 ? "%d cell eaten" : "%d cells eaten", n); return t; }

void snake_canvas(Rect r) {
    double g = snake_share(), t = now();
    if (G.game == SNAKE) advance();
    else if (G.bare != bleach_bare()) {
        G.bare = !G.bare;
        for (int i = 0; i < G.foods; i++) { G.food[i].alive = !G.bare; G.food[i].since = 0; }
        put_cells(0, 0, G.pw, G.ph);
        G.still_r.w = 0;
    }
    G.canvas = r;
    Map to = fit_in(r);
    G_map = (Map){ G.from.zoom + (to.zoom - G.from.zoom) * g, G.from.x + (to.x - G.from.x) * g, G.from.y + (to.y - G.from.y) * g };
    clip_push(r);
    int pw;
    u32 *px = ui_pixels(&pw);
    bool still = g >= 1;
    if (fade_cells(still)) ui_moving();
    if (still) {
        if (memcmp(&G.still_r, &r, sizeof r)) {
            mem_free(G.still);
            G.still = NEW_RAW(u32, (size_t)r.w * (size_t)r.h); G.still_r = r;
            BlitJob j = { G.still, r.w, r.x, r.y, r, G_map, 256 };
            parallel_draw(r.h, blit_row, &j);
        }
        for (int y = 0; y < r.h; y++) memcpy(px + (size_t)(r.y + y) * (size_t)pw + r.x, G.still + (size_t)y * (size_t)r.w, sizeof(u32) * (size_t)r.w);
    } else {
        G.still_r.w = 0;
        BlitJob j = { px, pw, 0, 0, r, G_map, G.example ? 256 : (u32)(g * 256) };
        parallel_draw(r.h, blit_row, &j);
        if (G.old) {                                       /* what was there before fades away */
            Rect o = rect_and(G.old_r, r);
            for (int y = o.y; y < o.y + o.h; y++) {
                u32 *q = px + (size_t)y * (size_t)pw;
                const u32 *b = G.old + (size_t)(y - G.old_r.y) * (size_t)G.old_r.w - G.old_r.x;
                for (int x = o.x; x < o.x + o.w; x++) q[x] = mix(b[x], q[x], (u32)(g * 256));
            }
        }
    }
    if (G.game == BLEACH) {
        bleach_draw(r, (BreakMap){ G_map.x, G_map.y, G_map.zoom * G.k }, g, G.on);
        clip_pop();
        return;
    }
    /* the walls */
    double x0 = wx(0), y0 = wy(0), x1 = wx(G.s.cols), y1 = wy(G.s.rows), line = 2 * ui_scale;
    draw_box(x0 - line / 2, y0 - line / 2, x1 + line / 2, y1 + line / 2, line, color_alpha(G.state == OVER && !G.full ? 0xff7a828e : 0xff1076bc, g));      /* the blue of the logo */
    /* a ring where a cell was eaten, and how many tiles it gives */
    if (still) for (int i = 0; i < G.pops; i++) {
        double age = t - G.pop[i].at;
        const Food *f = &G.food[G.pop[i].food];
        double x = G_map.x + G.pop[i].x * G_map.zoom, y = G_map.y + G.pop[i].y * G_map.zoom;
        if (ui_motion && age > 0 && age < 0.25) draw_ring(x, y, (0.5 + 2 * age) * (f->x1 - f->x0) * 0.62 * G_map.zoom, 2 * ui_scale, color_alpha(f->color, 0.8 * (1 - age / 0.25)));
    }
    draw_snake(r, g);
    if (still && G.most > 1 && G.state == PLAYING) for (int i = 0; i < G.pops; i++) {
        double age = t - G.pop[i].at, a = CLAMP(age / 0.1, 0, 1) * CLAMP((0.9 - age) / 0.3, 0, 1);
        if (a <= 0 || G.gain[G.pop[i].food] <= 10) continue;
        char text[16];
        snprintf(text, sizeof text, "%.1fx", G.gain[G.pop[i].food] / 10.0);
        int tw = text_width(text, FONT_NORMAL | FONT_BOLD), lh = line_height(FONT_NORMAL | FONT_BOLD);
        int x = CLAMP((int)(G_map.x + G.pop[i].x * G_map.zoom) - tw / 2, (int)x0 + S(4), (int)x1 - tw - S(4));
        int y = MAX((int)(G_map.y + G.pop[i].y * G_map.zoom - (ui_motion ? 22 * ui_smooth(MIN(age / 0.9, 1)) : 12) * ui_scale) - lh, (int)y0 + S(2));
        draw_round(rect(x - S(6), y - S(1), tw + S(12), lh + S(2)), S(8), color_alpha(0xff101215, 0.7 * a));
        draw_text(x, y, text, FONT_NORMAL | FONT_BOLD, color_alpha(color_mix(G.food[G.pop[i].food].color, 0xffffffff, 0.55), a));
    }
    double away = 2 * G.s.body[0].y > G.s.rows ? 0.16 : 0.84;      /* the cards leave the head in view */
    if (G.state == PLAYING) {
        if (ui_motion) ui_moving(); else ui_wake_in(MAX(G.last + pace() - t, 0.001));
        double a = t - G.praise;
        if (G.praise && a < 2.2) {
            char text[64];
            snprintf(text, sizeof text, "All %d cells eaten: here they are again, somewhere else", G.foods);
            double in = MIN(a / 0.2, 1) * MIN((2.2 - a) / 0.3, 1);
            int w = text_width(text, FONT_NORMAL) + S(40);
            Rect p = rect(r.x + (r.w - w) / 2, r.y + S(26), w, S(34));
            draw_round(p, S(17), color_alpha(0xe61b1e24, in));
            draw_text_in(p, text, FONT_NORMAL, color_alpha(T.text, in), ALIGN_CENTER);
        }
    }
    else if (G.on && G.state == READY) break_card(r, away, "Eat the cells", G.most > 1 ? "Cells with more spots make you longer. Arrow keys steer, Space pauses, Esc goes back to work." : "The arrow keys steer. Space pauses, Esc goes back to work.", g);
    else if (G.on && G.state == PAUSED) break_card(r, away, "Paused", "An arrow key or Space goes on, Esc goes back to work.", g);
    else if (G.on) {
        double a = ui_since(G.over + (ui_motion ? 0.5 : 0), 0.25);
        if (a < 1) ui_moving();
        char text[96];
        if (G.record) snprintf(text, sizeof text, "Your best so far. Space plays again.");
        else snprintf(text, sizeof text, "Your best is %d. Space plays again.", G.best);
        if (G.full) { snprintf(text, sizeof text, "%s, and no tile is left. Space plays again.", cells_eaten(G.s.score)); break_card(r, 0.5, "The perfect game", text, a * g); }
        else break_card(r, away, cells_eaten(G.s.score), text, a * g);
    }
    clip_pop();
}
static int state(void) { return G.game == BLEACH ? bleach_state() : G.state; }
static void go_on(void) {                                  /* Space, or the button */
    if (G.game == BLEACH) { bleach_go(); return; }
    if (G.state == PLAYING) G.state = PAUSED;
    else if (G.state == OVER) { if (now() - G.over > 0.5) new_game(); }
    else play();
    ui_refresh();
}
void snake_rest(void) { if (G.on && G.game == BLEACH) bleach_rest(); else if (G.on && G.state == PLAYING) { G.state = PAUSED; ui_refresh(); } }
void snake_bar(Rect r) {
    draw_rect(r, T.window);
    double g = snake_share();
    Rect in = rect(r.x + S(12), r.y + S(4), r.w - S(24), ROW);
    if (ui_button(cut_right(&in, S(118)), "Back to work", 0)) snake_toggle();
    cut_right(&in, S(8));
    if (ui_button(cut_right(&in, S(92)), state() == PLAYING ? "Pause##go" : state() == OVER ? "Play again##go" : state() == PAUSED ? "Go on##go" : "Start##go", 0)) { go_on(); }
    cut_right(&in, S(14));
    static const char *const games[] = { "Snake", "Photobleach" };
    int game = G.game;
    if (ui_tabs(cut_left(&in, S(210)), games, 2, &game) && G.on && game != G.game) {
        G.game = game;
        viewer_setting_set("break_game", json_int(game)); viewer_settings_save();
        begin();
        ui_refresh();
    }
    cut_left(&in, S(16));
    char t[160];
    char eaten[80];
    int score = G.game == BLEACH ? bleach_score() : G.s.score, best = G.game == BLEACH ? (int)json_num(viewer_setting("bleach_best"), 0) : G.best;
    if (G.game == BLEACH) snprintf(eaten, sizeof eaten, score == 1 ? "%d cell bleached" : "%d cells bleached", score);
    else snprintf(eaten, sizeof eaten, "%s", cells_eaten(score));
    draw_text_in(cut_left(&in, text_width(eaten, FONT_BOLD) + S(18)), eaten, FONT_BOLD, color_alpha(T.text, g), ALIGN_LEFT);
    if (G.game == BLEACH) bleach_line(t, sizeof t); else snprintf(t, sizeof t, "length %d", G.s.n);
    draw_text_in(cut_left(&in, text_width(t, FONT_NORMAL) + S(18)), t, FONT_NORMAL, color_alpha(T.text_dim, g), ALIGN_LEFT);
    if (best) { snprintf(t, sizeof t, "best %d", MAX(best, score)); draw_text_in(cut_left(&in, text_width(t, FONT_NORMAL) + S(18)), t, FONT_NORMAL, color_alpha(T.text_dim, g), ALIGN_LEFT); }
    if (pipeline_brief(t, sizeof t)) { G.ran = true; draw_text_in(in, t, FONT_NORMAL, color_alpha(T.warn, g), ALIGN_RIGHT); }
    else if (G.ran && !pipeline_busy()) draw_text_in(in, "The run has ended: back to work shows the result", FONT_NORMAL, color_alpha(T.ok, g), ALIGN_RIGHT);
    else if (G.example) draw_text_in(in, "No image with cells was open: these are from the example", FONT_NORMAL, color_alpha(T.text_off, g), ALIGN_RIGHT);
}
void snake_button(Rect r) {
    bool hit = ui_button(r, "##break", 0);
    /* a small snake */
    double x = r.x + r.w / 2.0, y = r.y + r.h / 2.0, u = ui_scale;
    static const double way[][2] = { { -7, 4 }, { -2, 4 }, { -2, -3.5 }, { 3.5, -3.5 }, { 3.5, 2 } };
    Color c = 0xff35b866;
    for (int i = 0; i + 1 < COUNT(way); i++) draw_line(x + way[i][0] * u, y + way[i][1] * u, x + way[i + 1][0] * u, y + way[i + 1][1] * u, 3 * u, c);
    for (int i = 0; i < COUNT(way); i++) draw_disc(x + way[i][0] * u, y + way[i][1] * u, (i == COUNT(way) - 1 ? 2.3 : 1.5) * u, c);
    draw_disc(x + 7 * u, y + 5.2 * u, 1.5 * u, 0xffed1c24);
    if (hit) snake_toggle();
    ui_tooltip(r, "Take a break: two games with the cells of this image (key B)");
}

/* ================================================================================== in and out */
void snake_toggle(void) { G.wanted = true; ui_refresh(); }
void snake_before_frame(void) {
    if (!G.on && G.turned && now() - G.turned >= 0.4) { G.turned = 0; pictures_free(); }
    if (!G.on && G.turned && !ui_motion) { G.turned = 0; pictures_free(); }
    if (!G.wanted) return;
    G.wanted = false;
    Viewer *v = A.viewer;
    if (G.on) {
        G.on = false; G.turned = now();
        if (G.state == PLAYING) G.state = PAUSED;
        bleach_rest();
        /* back to the image it came from; when another one is open by now (a step was done), that is shown at once */
        if (G.example || v != G.viewer || v->emptied != G.emptied || v->w != G.w || v->h != G.h || v->three) { G.turned = 0; pictures_free(); return; }
        G.from = (Map){ v->zoom, v->canvas.x - v->ox * v->zoom, v->canvas.y - v->oy * v->zoom };
        return;
    }
    Rect c = v->canvas;
    int w, h;
    plat_size(&w, &h);
    Rect window = rect(0, 0, w, h - S(58));
    G.best = (int)json_num(viewer_setting("snake_best"), 0);
    G.game = (int)json_num(viewer_setting("break_game"), SNAKE) == BLEACH ? BLEACH : SNAKE;
    take_image(window);
    G.on = true; G.ran = false; G.turned = ui_motion ? now() : 0;
    if (!ui_motion) G.turned = now() - 1;
    G.from = G.example || v->three ? fit_in(c.w > 0 ? c : window) : (Map){ v->zoom, c.x - v->ox * v->zoom, c.y - v->oy * v->zoom };
    if ((G.example || v->three) && ui_motion && c.w > 0 && c.h > 0 && c.x + c.w <= w && c.y + c.h <= h) {
        int pw;
        const u32 *px = ui_pixels(&pw);
        if (px && pw == w) {
            G.old = NEW_RAW(u32, (size_t)c.w * (size_t)c.h); G.old_r = c;
            for (int y = 0; y < c.h; y++) memcpy(G.old + (size_t)y * (size_t)c.w, px + (size_t)(c.y + y) * (size_t)pw + c.x, sizeof(u32) * (size_t)c.w);
        }
    }
    ui_focus_none();
}
void snake_keys(void) {
    if (!G.on) return;
    if (ui_key(KEY_ESCAPE, 0) || ui_key('B', 0)) { snake_toggle(); return; }
    if (G.game == BLEACH) { bleach_keys(G.canvas); return; }
    if (ui_key(' ', 0) || ui_key(KEY_ENTER, 0)) go_on();
    static const struct { int key, letter, dx, dy; } way[] = { { KEY_LEFT, 'A', -1, 0 }, { KEY_RIGHT, 'D', 1, 0 }, { KEY_UP, 'W', 0, -1 }, { KEY_DOWN, 'S', 0, 1 } };
    /* in the order in which they were pressed: ui_key gives one key at a time, so at most one of each per frame */
    for (int i = 0; i < COUNT(way); i++) {
        if (!ui_key(way[i].key, 0) && !ui_key(way[i].letter, 0)) continue;
        if (G.state == OVER) continue;
        bool starts = G.state != PLAYING;
        if (starts && way[i].dx == -G.s.dx && way[i].dy == -G.s.dy) continue;      /* straight back into itself */
        snake_turn(&G.s, way[i].dx, way[i].dy);
        if (starts) play();
    }
}
