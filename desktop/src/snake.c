/* snake.c - the break (see snake.h): Snake on the image that is open.

   The rules are in snake_rules.c. Here: the image becomes the field (its cells stay as they are, the rest steps back), the
   snake is drawn in the green of the logo and carries a dot in the colour of every cell it ate. The game works on its own copy
   of the picture and the masks: nothing of the image or the results is touched, and steps 1-3 go on below it. Without cells on
   screen it is played on the cells of the example image that the start-up animation brings along (intro.c). */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "snake.h"
#include "snake_rules.h"
#include "cells.h"
#include "intro.h"

enum { READY, PLAYING, PAUSED, OVER };
typedef struct { double zoom, x, y; } Map;                 /* picture pixel p lies at x + p * zoom in the window */
typedef struct { Color color; int x0, y0, x1, y1; double cx, cy; float alive; double since; bool back; } Food;      /* box and middle in pixels of the image; since: when it began to go (or to come back), 0: at rest */
static struct {
    bool on, wanted, example, ran;                         /* ran: steps 1-3 were at work during this break */
    double turned;                                         /* when the break began or ended */
    int state;
    Snake s;
    double last, over;                                     /* the time of the last step; of the end */
    long steps;
    struct { Color *v; int n, cap; } dots;                 /* of the tiles the snake grew, in the order in which they came */
    struct { long born; } lump[24]; int lumps;             /* what it just swallowed */
    int best; bool record;
    double praise;                                         /* all cells were eaten */
    Food *food; int foods;
    /* the picture, k x k pixels of the image in one */
    int w, h, k, pw, ph;
    u32 *shown, *back, *cell, *now;                        /* as the program shows it; without cells; the cells; what the game shows now */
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
        G.of[i] = who; G.cover[i] = (u8)(in * 255 / n);
        G.shown[i] = (u32)(f[0] / n) << 16 | (u32)(f[1] / n) << 8 | (u32)(f[2] / n);
        G.cell[i] = in ? (u32)(c[0] / in) << 16 | (u32)(c[1] / in) << 8 | (u32)(c[2] / in) : 0;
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
            if (x + d >= 0 && x + d < G.pw) { sum += G.cover[(size_t)y * (size_t)G.pw + (size_t)(x + d)]; n++; }
            if (y + d >= 0 && y + d < G.ph) { sum += G.cover[(size_t)(y + d) * (size_t)G.pw + (size_t)x]; n++; }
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
    mem_free(G.shown); mem_free(G.back); mem_free(G.cell); mem_free(G.now); mem_free(G.of); mem_free(G.cover); mem_free(G.still); mem_free(G.old); mem_free(G.food);
    G.shown = G.back = G.cell = G.now = G.still = G.old = NULL; G.of = NULL; G.cover = NULL; G.food = NULL; G.foods = 0;
    snake_free(&G.s);
}
static Map fit_in(Rect r) {
    double m = 12 * ui_scale, z = MAX(MIN((r.w - 2 * m) / G.w, (r.h - 2 * m) / G.h), 1e-3);
    return (Map){ z, floor(r.x + (r.w - z * G.w) / 2), floor(r.y + (r.h - z * G.h) / 2) };
}
static int by_size(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void new_game(void);

/* copies the open image (or the cells of the example) and lays the tiles over it */
static void take_image(Rect window) {
    pictures_free();
    Viewer *v = A.viewer;
    const Cells *c = v->w > 0 ? cells_of_view(v) : NULL;
    G.example = !c || !c->n;
    u32 *look, *shown;
    i32 *of;
    struct { double *v; int n, cap; } size = {0};
    if (G.example) {
        G.w = G.h = INTRO_FIELD;
        size_t n = (size_t)G.w * (size_t)G.h;
        look = NEW(u32, n); of = NEW(i32, n); shown = look;
        G.foods = intro_field(look, of);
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
    /* a cell is eaten on every tile of which it covers a third, and on the tile of its middle */
    struct { Bite *v; int n, cap; } bites = {0};
    for (int i = 0; i < G.foods; i++) {
        const Food *f = &G.food[i];
        int a = f->x0 * cols / G.w, b = MAX((f->x1 - 1) * cols / G.w, a), p = f->y0 * rows / G.h, q = MAX((f->y1 - 1) * rows / G.h, p);
        if (f->x1 <= f->x0) continue;
        for (int ty = p; ty <= q; ty++) for (int tx = a; tx <= b; tx++) {
            int x0 = tx * G.w / cols, x1 = (tx + 1) * G.w / cols, y0 = ty * G.h / rows, y1 = (ty + 1) * G.h / rows, n = 0;
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) n += of[(size_t)y * (size_t)G.w + (size_t)x] == i + 1;
            bool middle = (int)(f->cx * cols / G.w) == tx && (int)(f->cy * rows / G.h) == ty;
            if (middle || 3 * n >= (x1 - x0) * (y1 - y0)) PUSH(bites, ((Bite){ ty * cols + tx, i }));
        }
    }
    snake_start(&G.s, cols, rows, G.foods, bites.v, bites.n);
    mem_free(bites.v);
    /* the small picture: not smaller than what the window shows */
    G.k = MAX((int)(1 / (1.3 * fit_in(window).zoom)), 1);
    G.pw = G.w / G.k; G.ph = G.h / G.k;
    size_t n = (size_t)G.pw * (size_t)G.ph;
    G.shown = NEW(u32, n); G.back = NEW(u32, n); G.cell = NEW(u32, n); G.now = NEW(u32, n); G.of = NEW(i32, n); G.cover = NEW(u8, n);
    MakeJob j = { look, shown, of, 0, NEW(float, COARSE * COARSE) };
    parallel_draw(G.ph, make_row, &j);
    double *light = NEW(double, 2 * COARSE * COARSE), all[2] = {0};
    for (int y = 0; y < G.ph; y++) for (int x = 0; x < G.pw; x++) {
        size_t i = (size_t)y * (size_t)G.pw + (size_t)x;
        if (G.cover[i]) continue;
        double *q = light + 2 * (y * COARSE / G.ph * COARSE + x * COARSE / G.pw);
        q[0] += G.back[i]; q[1]++; all[0] += G.back[i]; all[1]++;
    }
    for (int i = 0; i < COARSE * COARSE; i++) j.grid[i] = (float)((light[2 * i] + 8 * all[0] / MAX(all[1], 1)) / (light[2 * i + 1] + 8));
    memcpy(G.now, G.back, n * sizeof(u32));
    parallel_draw(G.ph, back_row, &j);
    mem_free(light); mem_free(j.grid);
    if (shown != look) mem_free(shown);
    mem_free(look); mem_free(of);
    new_game();
}

/* ================================================================================== the game */
static void new_game(void) {
    /* the same field again: the bites are all in s */
    Snake *s = &G.s;
    int n = s->first[s->cols * s->rows];
    Bite *b = NEW_RAW(Bite, (size_t)n + 1);
    memcpy(b, s->bite, (size_t)n * sizeof *b);
    snake_start(s, s->cols, s->rows, G.foods, b, n);
    mem_free(b);
    for (int i = 0; i < G.foods; i++) { G.food[i].alive = 1; G.food[i].since = 0; }
    put_cells(0, 0, G.pw, G.ph);
    G.still_r.w = 0;
    G.dots.n = G.lumps = 0; G.steps = 0; G.praise = 0; G.record = false; G.state = READY;
}
static double pace(void) { return MAX(0.150 * pow(0.992, G.s.score), 0.080); }      /* seconds per step: a little faster with every cell */
static void play(void) { G.state = PLAYING; G.last = now(); ui_refresh(); }
static void step(double at) {
    Snake *s = &G.s;
    G.steps++;
    if (!snake_step(s)) {
        G.state = OVER; G.over = at;
        G.record = s->score > G.best && s->score > 0;
        if (G.record) { G.best = s->score; viewer_setting_set("snake_best", json_int(G.best)); viewer_settings_save(); }
        return;
    }
    for (int i = 0; i < s->n_ate; i++) {
        Food *f = &G.food[s->ate[i]];
        PUSH(G.dots, f->color);
        f->since = at + 0.35 * pace(); f->back = false;      /* when the mouth is there */
    }
    if (s->n_ate) {
        if (G.lumps == COUNT(G.lump)) memmove(G.lump, G.lump + 1, sizeof G.lump[0] * (size_t)--G.lumps);
        G.lump[G.lumps++].born = G.steps;
    }
    if (G.foods && !s->remain) {
        snake_refill(s);
        for (int i = 0; i < G.foods; i++) { G.food[i].back = true; G.food[i].since = at + 0.5 + 0.8 * i / G.foods; }
        G.praise = at;
    }
}
static void advance(void) {
    double t = now();
    if (G.state != PLAYING) return;
    if (dialog_open()) { G.state = PAUSED; return; }
    if (t - G.last > 0.6) G.last = t - pace();              /* the window stood still: no leap */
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
        int x0 = f->x0 / G.k - 1, y0 = f->y0 / G.k - 1, x1 = f->x1 / G.k + 2, y1 = f->y1 / G.k + 2;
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
    double dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, inv = len2 > 0 ? 1 / len2 : 0;
    for (int y = ay; y <= by; y++) {
        float *d = depth + (size_t)y * (size_t)c.w;
        double fy = c.y + y + 0.5 - y0;
        for (int x = ax; x <= bx; x++) {
            double fx = c.x + x + 0.5 - x0, t = CLAMP((fx * dx + fy * dy) * inv, 0, 1), ex = fx - t * dx, ey = fy - t * dy;
            float in = (float)(r0 + (r1 - r0) * t - sqrt(ex * ex + ey * ey) + reach);      /* > 0: within reach */
            if (in > d[x]) d[x] = in;
        }
    }
}
static double thick(double index, double r) {              /* of the body, index tiles behind the head */
    double tail = G.s.n - 1 - index, f = 1 - 0.45 * CLAMP(1 - tail / 2.5, 0, 1);
    for (int i = 0; i < G.lumps; i++) {
        double at = (double)(G.steps - G.lump[i].born) + CLAMP((now() - G.last) / pace(), 0, 1), d = index - at;
        if (fabs(d) < 1.6 && G.state == PLAYING && ui_motion) f += 0.26 * exp(-at / 9) * exp(-d * d * 2.2);
    }
    return r * f;
}
static void draw_snake(Rect c, double alpha) {
    const Snake *s = &G.s;
    double t = now(), p = G.state == PLAYING && ui_motion ? CLAMP((t - G.last) / pace(), 0, 1) : 1;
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
        enum { PIECES = 3 };
        for (int k = 0; k < PIECES; k++) {
            double a = (double)k / PIECES, b = (k + 1.0) / PIECES;
            tube(c, x + (nx - x) * a, y + (ny - y) * a, thick(at + (next - at) * a, r), x + (nx - x) * b, y + (ny - y) * b, thick(at + (next - at) * b, r), reach, box);
        }
        x = nx; y = ny; at = next;
    }
    tube(c, x_0, y_0, 1.16 * r, x_0, y_0, 1.16 * r, reach, box);
    /* the end: it fades to grey and blinks twice */
    double dead = G.state == OVER ? ui_motion ? CLAMP((t - G.over) / 0.9, 0, 1) : 1 : 0;
    if (dead > 0 && dead < 1) { alpha *= 0.55 + 0.45 * cos(dead * 4 * 3.14159265); ui_moving(); }
    Color rim = color_mix(0xff0b4a26, 0xff33383f, dead), body = color_mix(0xff1ea650, 0xff6b727c, dead), light = color_mix(0xff7be8a0, 0xffa9b0ba, dead);
    int pw;
    u32 *px = ui_pixels(&pw), ramp[257];
    for (int i = 0; i <= 256; i++) {
        double u = i / 256.0;
        ramp[i] = (u < 0.2 ? color_mix(rim, body, ui_smooth(u / 0.2)) : color_mix(body, light, 0.75 * pow((u - 0.2) / 0.8, 1.6))) & 0xffffff;
    }
    for (int yy = box[1]; yy < box[3]; yy++) {
        float *d = depth + (size_t)yy * (size_t)c.w;
        u32 *o = px + (size_t)(c.y + yy) * (size_t)pw + c.x;
        for (int xx = box[0]; xx < box[2]; xx++) {
            if (d[xx] <= 0) continue;
            double in = d[xx] - reach, cover = CLAMP(in + 0.5, 0, 1);
            if (cover < 1) o[xx] = mix(o[xx], 0, (u32)(110 * alpha * CLAMP(d[xx] / reach, 0, 1)));      /* a soft shadow around it */
            if (cover > 0) o[xx] = mix(o[xx], ramp[(int)(CLAMP(in / r, 0, 1) * 256)], (u32)(cover * alpha * 256));
            d[xx] = 0;
        }
    }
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
static void card(Rect c, double y, const char *title, const char *text, double alpha) {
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
    advance();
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
    /* the walls */
    double x0 = wx(0), y0 = wy(0), x1 = wx(G.s.cols), y1 = wy(G.s.rows), line = 2 * ui_scale;
    draw_box(x0 - line / 2, y0 - line / 2, x1 + line / 2, y1 + line / 2, line, color_alpha(G.state == OVER ? 0xff7a828e : 0xff1076bc, g));      /* the blue of the logo */
    /* a ring where a cell was eaten */
    if (still && ui_motion) for (int i = 0; i < G.s.n_ate; i++) {
        double a = (t - G.last - 0.35 * pace()) / 0.25;
        const Food *f = &G.food[G.s.ate[i]];
        if (a > 0 && a < 1) draw_ring(G_map.x + f->cx * G_map.zoom, G_map.y + f->cy * G_map.zoom, (0.5 + 0.5 * a) * (f->x1 - f->x0) * 0.62 * G_map.zoom, 2 * ui_scale, color_alpha(f->color, 0.8 * (1 - a)));
    }
    draw_snake(r, g);
    double away = 2 * G.s.body[0].y > G.s.rows ? 0.16 : 0.84;      /* the cards leave the head in view */
    if (G.state == PLAYING) {
        if (ui_motion) ui_moving(); else ui_wake_in(MAX(G.last + pace() - t, 0.001));
        double a = t - G.praise;
        if (G.praise && a < 2.2) {
            char text[64];
            snprintf(text, sizeof text, "All %d cells eaten, and they grow back", G.foods);
            double in = MIN(a / 0.2, 1) * MIN((2.2 - a) / 0.3, 1);
            int w = text_width(text, FONT_NORMAL) + S(40);
            Rect p = rect(r.x + (r.w - w) / 2, r.y + S(26), w, S(34));
            draw_round(p, S(17), color_alpha(0xe61b1e24, in));
            draw_text_in(p, text, FONT_NORMAL, color_alpha(T.text, in), ALIGN_CENTER);
        }
    }
    else if (G.on && G.state == READY) card(r, away, "Eat the cells", "The arrow keys steer. Space pauses, Esc goes back to work.", g);
    else if (G.on && G.state == PAUSED) card(r, away, "Paused", "An arrow key or Space goes on, Esc goes back to work.", g);
    else if (G.on) {
        double a = ui_since(G.over + (ui_motion ? 0.5 : 0), 0.25);
        if (a < 1) ui_moving();
        char text[96];
        if (G.record) snprintf(text, sizeof text, "Your best so far. Space plays again.");
        else snprintf(text, sizeof text, "Your best is %d. Space plays again.", G.best);
        card(r, away, cells_eaten(G.s.score), text, a * g);
    }
    clip_pop();
}
static void go_on(void) {                                  /* Space, or a click on the field */
    if (G.state == PLAYING) G.state = PAUSED;
    else if (G.state == OVER) { if (now() - G.over > 0.5) new_game(); }
    else play();
    ui_refresh();
}
void snake_rest(void) { if (G.on && G.state == PLAYING) { G.state = PAUSED; ui_refresh(); } }
void snake_bar(Rect r) {
    draw_rect(r, T.window);
    double g = snake_share();
    Rect in = rect(r.x + S(12), r.y + S(4), r.w - S(24), ROW);
    if (ui_button(cut_right(&in, S(118)), "Back to work", 0)) snake_toggle();
    cut_right(&in, S(8));
    if (ui_button(cut_right(&in, S(92)), G.state == PLAYING ? "Pause##go" : G.state == OVER ? "Play again##go" : G.state == PAUSED ? "Go on##go" : "Start##go", 0)) { go_on(); }
    cut_right(&in, S(14));
    char t[160];
    const char *eaten = cells_eaten(G.s.score);
    draw_text_in(cut_left(&in, text_width(eaten, FONT_BOLD) + S(18)), eaten, FONT_BOLD, color_alpha(T.text, g), ALIGN_LEFT);
    if (G.best) { snprintf(t, sizeof t, "best %d", MAX(G.best, G.s.score)); draw_text_in(cut_left(&in, text_width(t, FONT_NORMAL) + S(18)), t, FONT_NORMAL, color_alpha(T.text_dim, g), ALIGN_LEFT); }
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
    ui_tooltip(r, "Take a break: eat the cells with a snake (key B)");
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
