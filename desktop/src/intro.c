/* intro.c - the start-up animation (see intro.h).

   The first half of this file is a small renderer: a frame is a list of things to draw (glowing spots, cell pictures, lines,
   discs), and the window is cut into horizontal bands that are filled on all cores, in floating-point colours, so that many
   faint glows can be added up. The second half holds the films. tools/mkintro.py makes the data. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "intro.h"
#include "intro_data.h"
#include "deflate.h"

#define PI 3.14159265358979323846
#define TAU (2 * PI)
typedef float V4 __attribute__((vector_size(16), aligned(16)));
typedef struct { float x, y; } Pt;
typedef struct { float r, g, b; } Rgb;
const char *const intro_names[INTRO_KINDS] = { "dive", "fish", "escape", "colony", "stack", "microscope", "division",
    "segmentation", "count", "landscape", "burst", "cycle", "petri", "hunt", "catch", "school", "fireworks", "chase", "lantern", "lock" };

/* ================================================================================================= the data */
enum { PLANES = 5, MIPS = 4, MAX_LISTS = 64 };
typedef struct { int x, y; float nx, ny; bool nucleus; } Cell;
typedef struct { int x, y, z, channel; bool own; Pt to; float t0; bool lost; } Spot;               /* lost: in none of the whole cells */
typedef struct { Pt *p; int n; float start; } Path;
typedef struct { float x, y; int colour; Pt from, to; float angle, radius; } Scale;       /* one spot of the fish */
static struct {
    bool ready;
    Cell *cell; Spot *spot; Path list[MAX_LISTS];          /* the walls first, then the routes */
    float mother[HERO_M], bud[HERO_B];
    float *picture[MIPS];                                  /* cell pictures, at full, half, quarter, ... size: 5 planes for each cell */
    int box[MIPS][64][4];                                  /* the part of each picture that is not empty: x0, y0, x1, y1 */
    Pt *wall; int walls;                                   /* all points of the maze, from the outside to the middle */
    Scale *fish; int scales;
    int whole[64], wholes;                                 /* the cells that are not cut off by the edge of the image */
    int hero, hero_bud, stop_at[5];                        /* the chosen cell; the dots of the maze from the end of the route to its start */
    float stop[5], eaten;
} X;

static const double LMX = 722, LMY = 789, LBX = 1584, LBY = 383, RM = 692, RB = 358;       /* mother and bud of the logo, in its own units */
static const Pt ROUTE_DOT[5] = { { 781, 185 }, { 1231, 547 }, { 838, 1069 }, { 398, 1107 }, { 933, 1355 } };
static const Pt BUD_DOT[6] = { { 1587, 115 }, { 1698, 185 }, { 1838, 281 }, { 1668, 329 }, { 1401, 438 }, { 1838, 438 } };
static const float CRUMB[4][4] = { { 489, 393, -1, -1 }, { 441, 428, -1, -1 }, { 486, 405, -1, 1 }, { 472, 430, -1, 1 } };
static const float EATER[5][3] = { { 406, 469, -26 }, { 858, 615, 180 }, { 1292, 595, -146 }, { 119, 808, -26 }, { 696, 1157, -26 } };

static double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static double part(double x, double a, double b) { return clamp01((x - a) / (b - a)); }     /* 0 at a, 1 at b */
static double smooth(double x) { return x * x * x * (x * (6 * x - 15) + 10); }
static double slow_end(double x) { return 1 - (1 - x) * (1 - x) * (1 - x); }
static double bounce(double x) { double y = x - 1; return x <= 0 ? 0 : 1 + 2.4 * y * y * y + 1.4 * y * y; }          /* a little too far, then back */
static double mix(double a, double b, double t) { return a + (b - a) * t; }
static double chance(double i) { double x = sin(i * 127.1 + 11.7) * 43758.5453; return x - floor(x); }                /* the same "random" number every time */

static int outside_first(const void *a, const void *b) {
    const Pt *p = a, *q = b;
    double d = hypot(q->x - LMX, q->y - LMY) - hypot(p->x - LMX, p->y - LMY);
    return d < 0 ? -1 : d > 0;
}
static double fish_body(double u) { return u < 0 || u > 1 ? 0 : .205 * pow(sin(PI * MIN(1, pow(u, .62) * .985)), .8) + .018; }
static int in_fish(double x, double y) {                   /* 1 body, 2 tail, 3 fins; the nose is at 0,0, the tail at -1.14 */
    double u = -x / .82, b = fish_body(u), a = fabs(y);
    if (a < b) return 1;
    if (x < -.76 && x > -1.14 && a < (-.76 - x) * .78 + .02 && a >= MAX(0, (-.97 - x) * 1.75)) return 2;
    if (x < -.27 && x > -.66 && y < 0 && a < b + .13 * sin(PI * pow(part(-x, .27, .66), .6))) return 3;
    if (x < -.36 && x > -.56 && y > 0 && a < b + .10 * sin(PI * pow(part(-x, .36, .56), .7))) return 3;
    return 0;
}
static int by_x(const void *a, const void *b) { float d = ((const Scale *)a)->x - ((const Scale *)b)->x; return d < 0 ? -1 : d > 0; }
static void make_fish(void) {
    enum { WANT = 1600 };
    X.fish = NEW(Scale, WANT);
    int n = 0, seen = 0;
    for (int i = 0; n < WANT && i < 400000; i++) {
        double x = -1.16 * chance(i * 1.13 + .5), y = (chance(i * 2.71 + 9.1) - .5) * .86;
        int k = in_fish(x, y);
        if (!k) continue;
        bool edge = !in_fish(x + .022, y) || !in_fish(x - .022, y) || !in_fish(x, y + .022) || !in_fish(x, y - .022);
        if (!edge && seen++ % 5 > 1) continue;                                       /* more of them along the edge */
        if (edge) seen++;
        if (hypot(x + .15, y + .045) < .05) continue;                                /* room for the eye */
        bool stripe = k == 1 && (fabs(x + .30 - y * y * 1.2) < .035 || fabs(x + .56 - y * y * 1.2) < .035);
        X.fish[n++] = (Scale){ (float)x, (float)y, k > 1 ? 2 : stripe ? 0 : 1, { 0, 0 }, { 0, 0 }, 0, 0 };
    }
    qsort(X.fish, (size_t)n, sizeof(Scale), by_x);
    X.scales = n;
    for (int j = 0; j < n; j++) {                          /* tail to the outer walls of the maze, head to the inner ones */
        Scale *p = &X.fish[j];
        const Spot *f = &X.spot[(int)(chance(j + 40) * intro_header.spots)];
        p->from = (Pt){ f->x / 512.0f - .5f, f->y / 512.0f - .5f };
        p->to = X.wall[MIN((int)((j + chance(j)) / n * X.walls), X.walls - 1)];
        p->angle = (float)atan2(p->to.y - LMY, p->to.x - LMX);
        p->radius = (float)hypot(p->to.x - LMX, p->to.y - LMY);
    }
}

static int nearest_cell(const float at[2]) {
    int best = 0; double d = 1e9;
    for (int i = 0; i < intro_header.cells; i++) { double q = hypot(X.cell[i].x - at[0], X.cell[i].y - at[1]); if (q < d) { d = q; best = i; } }
    return best;
}
static float where_on_route(double x, double y) {
    const Path *r = &X.list[intro_header.walls];
    int best = 0; double d = 1e9;
    for (int i = 0; i < r->n; i++) { double q = hypot(r->p[i].x - x, r->p[i].y - y); if (q < d) { d = q; best = i; } }
    return (float)best / (float)(r->n - 1);
}
static void unpack(void) {
    if (X.ready) return;
    const IntroHeader *h = &intro_header;
    /* text -> packed bytes -> the numbers and the pictures */
    u8 value[256] = {0};
    for (int i = 0; i < 85; i++) value[(u8)intro_alphabet[i]] = (u8)i;
    int words = (h->packed_bytes + 3) / 4;
    u32 *packed = NEW_RAW(u32, words);
    const char *t = intro_packed;
    for (int i = 0; i < words; i++, t += 5) {
        u32 v = 0;
        for (int k = 4; k >= 0; k--) v = v * 85 + value[(u8)t[k]];
        packed[i] = v;
    }
    u8 *raw = mem_raw((size_t)h->raw_bytes);
    if (inflate_to((u8 *)packed, (size_t)h->packed_bytes, raw, (size_t)h->raw_bytes, true) != (size_t)h->raw_bytes) fail("the start-up animation is damaged");
    const int16_t *n = (const int16_t *)raw;
    X.cell = NEW(Cell, h->cells);
    for (int i = 0; i < h->cells; i++, n += 5) X.cell[i] = (Cell){ n[0], n[1], n[2] / 10.0f, n[3] / 10.0f, n[4] != 0 };
    X.spot = NEW(Spot, h->spots);
    for (int i = 0; i < h->spots; i++, n += 4) X.spot[i] = (Spot){ n[0], n[1], n[2], n[3], false, { 0, 0 }, 0, false };
    for (int i = 0; i < HERO_M; i++) X.mother[i] = *n++ / 100.0f;
    for (int i = 0; i < HERO_B; i++) X.bud[i] = *n++ / 100.0f;
    int lists = h->walls + h->routes;
    const int16_t *len = n;
    n += lists;
    for (int i = 0; i < lists; i++) {
        Path *l = &X.list[i];
        l->n = len[i]; l->p = NEW(Pt, l->n);
        for (int k = 0; k < l->n; k++, n += 2) l->p[k] = (Pt){ n[0] / 10.0f, n[1] / 10.0f };
        if (i >= h->walls) continue;
        double near = 1e9;
        for (int k = 0; k < l->n; k++) near = MIN(near, hypot(l->p[k].x - LMX, l->p[k].y - LMY));
        l->start = (float)(near / 650); X.walls += l->n;                             /* the maze grows from the middle outwards */
    }
    /* the pictures and their smaller versions */
    const u8 *d = raw + 2 * h->numbers;
    for (int m = 0; m < MIPS; m++) {
        int p = CELL_P >> m;
        X.picture[m] = NEW(float, h->cells * p * p * PLANES);
        for (int c = 0; c < h->cells; c++) {
            float *to = X.picture[m] + (size_t)c * (size_t)(p * p * PLANES);
            const float *big = m ? X.picture[m - 1] + (size_t)c * (size_t)(4 * p * p * PLANES) : NULL;
            int *b = X.box[m][c];
            b[0] = b[1] = p; b[2] = b[3] = 0;
            for (int y = 0; y < p; y++) for (int k = 0; k < PLANES; k++) {
                int v = 0;
                const u8 *from = d + ((size_t)k * (size_t)h->cells + (size_t)c) * CELL_P * CELL_P + (size_t)y * CELL_P;
                for (int x = 0; x < p; x++) {
                    float f;
                    if (m) {
                        const float *q = big + (2 * y * 2 * p + 2 * x) * PLANES + k;
                        f = (q[0] + q[PLANES] + q[2 * p * PLANES] + q[(2 * p + 1) * PLANES]) / 4;
                    } else { v = (v + from[x]) & 255; f = (float)v / 63.0f; }
                    to[(y * p + x) * PLANES + k] = f;
                    if (f > 0) { b[0] = MIN(b[0], x); b[1] = MIN(b[1], y); b[2] = MAX(b[2], x); b[3] = MAX(b[3], y); }
                }
            }
        }
    }
    mem_free(raw); mem_free(packed);
    X.wall = NEW(Pt, X.walls);
    int w = 0;
    for (int i = 0; i < h->walls; i++) for (int k = 0; k < X.list[i].n; k++) X.wall[w++] = X.list[i].p[k];
    qsort(X.wall, (size_t)X.walls, sizeof(Pt), outside_first);
    for (int i = 0; i < h->cells; i++) {
        const int *b = X.box[0][i];
        int x = X.cell[i].x - CELL_P / 2, y = X.cell[i].y - CELL_P / 2;
        if (x + b[0] > 8 && y + b[1] > 8 && x + b[2] < 503 && y + b[3] < 503) X.whole[X.wholes++] = i;
    }
    X.hero = nearest_cell(h->hero); X.hero_bud = nearest_cell(h->bud);
    /* the spots of the chosen cell become the dots of the logo; those left over go to the walls */
    int k = 0;
    for (int i = 0; i < h->spots; i++) {
        Spot *p = &X.spot[i];
        p->t0 = (float)(.95 + .28 * p->channel + .75 * chance(i));
        p->own = hypot(p->x - h->hero[0], p->y - h->hero[1]) < 40 || hypot(p->x - h->bud[0], p->y - h->bud[1]) < 26;
        if (!p->own) continue;
        p->to = k < 5 ? ROUTE_DOT[k] : k < 11 ? BUD_DOT[k - 5] : X.wall[(int)(chance(i + 90) * X.walls)];
        k++;
    }
    for (int i = 0; i < 5; i++) {                          /* sorted: the furthest first */
        float at = where_on_route(ROUTE_DOT[i].x, ROUTE_DOT[i].y);
        int j = i;
        while (j > 0 && X.stop[j - 1] < at) { X.stop[j] = X.stop[j - 1]; X.stop_at[j] = X.stop_at[j - 1]; j--; }
        X.stop[j] = at; X.stop_at[j] = i;
    }
    X.eaten = where_on_route(465, 412);
    make_fish();
    X.ready = true;
}

/* ================================================================================================= the renderer */
typedef enum { OP_GLOW, OP_CELL, OP_LINES, OP_TRAIL, OP_RING, OP_DISC, OP_PIE, OP_CORNER, OP_BODY, OP_SHEET, OP_MASK, OP_SHINE, OP_AREA, OP_SOFT } OpKind;
typedef struct { float x0, y0, x1, y1, strength, half; } Seg;
typedef struct {
    OpKind kind;
    float x0, y0, x1, y1;                                  /* what it covers */
    float x, y, r, a;
    Rgb colour;
    int first, n;                                          /* lines: the pieces; glow: which profile; cell: which mixed picture */
    float half[3], alpha[3];                               /* up to three line widths on top of each other */
    bool add;                                              /* adds light; otherwise paints over */
    float clip_x, clip_y, clip_r;                          /* clip_r > 0: only inside this circle */
    float cx, cy, cr, p, q, s;                             /* the second circle (OP_BODY, OP_RING); the turn of a cell; the mouth of an eater */
    int mip, cell;
} Op;
typedef struct { int cell, mip; float f, d, c; size_t at; } Mixed;
static struct {
    int w, h, bands;
    struct { Op *v; int n, cap; } op;
    struct { Seg *v; int n, cap; } seg;
    struct { Mixed *v; int n, cap; } mixed;
    V4 *texel; size_t texels, texel_cap;
    u32 *out;
    float light;                                           /* the first frames come up from the dark */
    bool softened;                                         /* bright light is toned down, once in each frame, before the logo */
    double s, ox, oy, dpr;                                 /* the logo's units to pixels; the smallest spots grow with dpr */
} R;
static const float KNEE = .78f;
enum { BAND = 32, STEPS = 512, SIZES = 12 };
enum { GREEN, GOLD, MAGENTA, BLUE, RED, GLOWS };
static const float GLOW_RGB[GLOWS][3] = { { 60, 255, 120 }, { 255, 196, 40 }, { 255, 70, 235 }, { 70, 130, 255 }, { 255, 50, 50 } };
static const float SIZE_PX[SIZES] = { 1.5f, 2, 2.7f, 3.6f, 5, 7, 10, 15, 24, 45, 100, 1e6f };
static float shine_table[SIZES][STEPS + 2][2];               /* the same for any colour: how much of the colour, how much white */
static V4 (*glow_table)[SIZES][STEPS + 2];                 /* colour by (distance / radius)^2, for every colour and size */

static void make_glows(void) {
    if (glow_table) return;
    glow_table = mem(sizeof(V4) * GLOWS * SIZES * (STEPS + 2));
    for (int c = 0; c < GLOWS; c++) for (int z = 0; z < SIZES; z++) for (int i = 0; i < STEPS; i++) {
        /* a small spot is blurred by the size of a pixel, so that it does not flicker when it moves */
        double e2 = (double)i / STEPS, e = sqrt(e2), px = .42 / SIZE_PX[z], a = .13 * .13, b = .34 * .34, a2 = a + 2 * px * px, b2 = b + 2 * px * px;
        double core = exp(-e2 / a2) * a / a2, halo = .55 * exp(-e2 / b2) * b / b2 * (1 - e), v = MIN(1, core + halo), edge = MIN(1, (1 - e) * 5);
        V4 q = { 0 };
        for (int k = 0; k < 3; k++) q[k] = (float)(mix(GLOW_RGB[c][k] / 255, 1, core * .75) * v * edge);
        glow_table[c][z][i] = q;
        shine_table[z][i][0] = (float)((1 - core * .75) * v * edge); shine_table[z][i][1] = (float)(core * .75 * v * edge);
    }
}

typedef struct Scratch { struct Scratch *next; size_t bytes; V4 *light; float *near; } Scratch;
static Scratch *scratch_free;
static Mutex *scratch_lock;
static Scratch *scratch_get(void) {                        /* one for every thread at work */
    size_t n = (size_t)(R.w + 8) * BAND;
    mutex_lock(scratch_lock);
    Scratch *s = scratch_free;
    if (s) scratch_free = s->next;
    mutex_unlock(scratch_lock);
    if (!s) s = calloc(1, sizeof *s);
    if (s && s->bytes < n) {
        free(s->near);
        s->near = NULL;
        if (s->light) mem_free(s->light);
        s->light = mem_raw(n * sizeof(V4)); mem_disown(s->light);
        s->near = malloc(n * sizeof(float));
        s->bytes = n;
    }
    if (!s || !s->near) fail("not enough memory for the start-up animation");
    return s;
}
static void scratch_put(Scratch *s) { mutex_lock(scratch_lock); s->next = scratch_free; scratch_free = s; mutex_unlock(scratch_lock); }

static inline V4 v4(float x) { return (V4){ x, x, x, x }; }
static inline float unit(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static inline V4 vmin1(V4 v) { V4 one = v4(1); typedef int I4 __attribute__((vector_size(16))); I4 m = v < one; return (V4)(((I4)v & m) | ((I4)one & ~m)); }
static inline void paint(V4 *p, V4 c, float a, bool add) { if (add) *p += c * v4(a); else { V4 o = vmin1(*p); *p = o + (c - o) * v4(a); } }

static void draw_cell(const Op *o, V4 *row, int y, int xa, int xb) {
    int p = CELL_P >> o->mip;
    const int *b = X.box[o->mip][o->cell];
    const V4 *tex = R.texel + R.mixed.v[o->first].at;
    /* from the screen to the picture: turn back, scale back */
    float du = o->p, dv = -o->q, u = (((float)xa + .5f - o->x) * o->p + ((float)y + .5f - o->y) * o->q) + (float)p / 2 - .5f,
          v = (-((float)xa + .5f - o->x) * o->q + ((float)y + .5f - o->y) * o->p) + (float)p / 2 - .5f;
    /* the part of the row that hits the picture */
    float lo = 0, hi = (float)(xb - xa);
    const float from[2] = { u, v }, step[2] = { du, dv }, mn[2] = { (float)b[0] - 1, (float)b[1] - 1 }, mx[2] = { (float)b[2] + 1, (float)b[3] + 1 };
    for (int k = 0; k < 2; k++) {
        if (fabsf(step[k]) < 1e-6f) { if (from[k] <= mn[k] || from[k] >= mx[k]) return; continue; }
        float a = (mn[k] - from[k]) / step[k], c = (mx[k] - from[k]) / step[k];
        lo = MAX(lo, MIN(a, c)); hi = MIN(hi, MAX(a, c));
    }
    int i0 = (int)ceilf(lo), i1 = (int)floorf(hi);
    for (int i = MAX(i0, 0); i < MIN(i1 + 1, xb - xa); i++) {
        float fu = u + du * (float)i, fv = v + dv * (float)i;
        int iu = (int)(fu + 1) - 1, iv = (int)(fv + 1) - 1;                          /* rounds down, also just below 0 */
        if (iu < 0 || iv < 0 || iu >= p - 1 || iv >= p - 1) continue;
        const V4 *t = tex + iv * p + iu;
        V4 a = v4(fu - (float)iu), c = v4(fv - (float)iv);
        V4 top = t[0] + (t[1] - t[0]) * a, low = t[p] + (t[p + 1] - t[p]) * a;
        row[xa + i] += top + (low - top) * c;
    }
}
static void draw_lines(const Op *o, Scratch *s, int y0, int y1, int bx0, int bx1, int by0, int by1) {
    int w = bx1 - bx0;
    bool trail = o->kind == OP_TRAIL;
    float reach = 0;
    for (int k = 0; k < 3; k++) if (o->alpha[k] > 0) reach = MAX(reach, o->half[k] + .5f);
    float far2 = reach * reach + 1;
    for (int i = 0; i < w * (by1 - by0); i++) s->near[i] = trail ? 0 : far2;
    for (int i = o->first; i < o->first + o->n; i++) {     /* for every pixel the distance to the nearest line (trail: the strongest piece) */
        const Seg *g = &R.seg.v[i];
        float pad = trail ? g->half + .5f : reach;
        int xa = MAX((int)floorf(MIN(g->x0, g->x1) - pad), bx0), xb = MIN((int)ceilf(MAX(g->x0, g->x1) + pad) + 1, bx1);
        int ya = MAX((int)floorf(MIN(g->y0, g->y1) - pad), by0), yb = MIN((int)ceilf(MAX(g->y0, g->y1) + pad) + 1, by1);
        float dx = g->x1 - g->x0, dy = g->y1 - g->y0, len2 = dx * dx + dy * dy, inv = len2 > 0 ? 1 / len2 : 0;
        for (int y = ya; y < yb; y++) {
            float *n = s->near + (y - by0) * w - bx0, py = (float)y + .5f - g->y0;
            for (int x = xa; x < xb; x++) {
                float px = (float)x + .5f - g->x0, t = (px * dx + py * dy) * inv;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float ex = px - t * dx, ey = py - t * dy, d2 = ex * ex + ey * ey;
                if (trail) { float c = unit(g->half + .5f - sqrtf(d2)) * g->strength; if (c > n[x]) n[x] = c; }
                else if (d2 < n[x]) n[x] = d2;
            }
        }
    }
    V4 c = { o->colour.r, o->colour.g, o->colour.b, 0 };
    for (int y = by0; y < by1; y++) {
        const float *n = s->near + (y - by0) * w - bx0;
        V4 *row = s->light + (y - y0) * R.w;
        for (int x = bx0; x < bx1; x++) {
            float a = 0;
            if (trail) a = n[x] * o->a;
            else if (n[x] < far2) {
                float d = sqrtf(n[x]);
                for (int k = 0; k < 3; k++) {
                    if (k < 2 && o->alpha[k + 1] > 0) { float e = d / (o->half[k] + .5f); if (e < 1) { e = 1 - e * e; a += 1.5f * o->alpha[k] * e * e; } }          /* the light around a line fades out */
                    else a += o->alpha[k] * MIN(unit(o->half[k] + .5f - d), 2 * o->half[k]);
                }
            }
            if (a <= 0) continue;
            if (o->clip_r > 0) a *= unit(o->clip_r + .5f - hypotf((float)x + .5f - o->clip_x, (float)y + .5f - o->clip_y));
            if (a > 0) paint(&row[x], c, a, o->add);
        }
    }
    (void)y1;
}
static void draw_area(const Op *o, V4 *row, float *cover, int y, int xa, int xb) {     /* one row of what the pieces enclose, sampled at four heights */
    enum { SAMPLES = 4, CUTS = 64 };
    float a = o->a * (o->p > 0 ? unit(1 - ((float)y + .5f) / o->p) : 1);
    V4 c = { o->colour.r, o->colour.g, o->colour.b, 0 };
    if (a <= 0) return;
    for (int x = xa; x < xb; x++) cover[x - xa] = 0;
    for (int k = 0; k < SAMPLES; k++) {
        float at = (float)y + ((float)k + .5f) / SAMPLES, cut[CUTS];
        int n = 0;
        for (int i = o->first; i < o->first + o->n; i++) {
            const Seg *g = &R.seg.v[i];
            if ((g->y0 <= at) == (g->y1 <= at) || n == CUTS) continue;
            float x = g->x0 + (at - g->y0) * (g->x1 - g->x0) / (g->y1 - g->y0);
            int j = n++;
            while (j > 0 && cut[j - 1] > x) { cut[j] = cut[j - 1]; j--; }
            cut[j] = x;
        }
        for (int i = 0; i + 1 < n; i += 2) {
            float l = MAX(cut[i], (float)xa), r = MIN(cut[i + 1], (float)xb);
            for (int x = (int)l; x < xb && (float)x < r; x++) cover[x - xa] += (MIN(r, (float)x + 1) - MAX(l, (float)x)) / SAMPLES;
        }
    }
    for (int x = xa; x < xb; x++) if (cover[x - xa] > 0) paint(&row[x], c, unit(cover[x - xa]) * a, o->add);
}
static void band_job(void *ctx, int band) {
    (void)ctx;
    Scratch *s = scratch_get();
    int y0 = band * BAND, y1 = MIN(y0 + BAND, R.h);
    const V4 ground = { 3 / 255.0f, 4 / 255.0f, 8 / 255.0f, 0 };
    const V4 night = { .012f, .030f, .068f, 0 };           /* a little light in the middle, as if there is water or glass */
    for (int y = y0; y < y1; y++) {
        V4 *row = s->light + (y - y0) * R.w;
        float ey = ((float)y - .46f * (float)R.h) / (.80f * (float)R.h), ex = -.5f / .68f, d = 1 / (.68f * (float)R.w);
        for (int x = 0; x < R.w; x++, ex += d) { float e = 1 - ex * ex - ey * ey; row[x] = e > 0 ? ground + night * v4(e * e) : ground; }
    }
    for (int i = 0; i < R.op.n; i++) {
        const Op *o = &R.op.v[i];
        if (o->y1 <= (float)y0 || o->y0 >= (float)y1) continue;
        int bx0 = MAX((int)floorf(MAX(o->x0, 0)), 0), bx1 = (int)ceilf(MIN(o->x1, (float)R.w)), by0 = MAX((int)floorf(MAX(o->y0, 0)), y0), by1 = MIN((int)ceilf(MIN(o->y1, (float)R.h)), y1);
        if (bx0 >= bx1 || by0 >= by1) continue;
        if (o->kind == OP_LINES || o->kind == OP_TRAIL) { draw_lines(o, s, y0, y1, bx0, bx1, by0, by1); continue; }
        V4 c = { o->colour.r, o->colour.g, o->colour.b, 0 };
        for (int y = by0; y < by1; y++) {
            V4 *row = s->light + (y - y0) * R.w;
            float dy = (float)y + .5f - o->y;
            switch (o->kind) {
            case OP_GLOW: {
                const V4 *t = glow_table[o->first][o->n];
                float k = STEPS / (o->r * o->r), rest = o->r * o->r - dy * dy;
                if (rest <= 0) break;
                float half = sqrtf(rest);
                int xa = MAX((int)ceilf(o->x - half - .5f), bx0), xb = MIN((int)floorf(o->x + half - .5f) + 1, bx1);
                V4 a = v4(o->a);
                for (int x = xa; x < xb; x++) {
                    float dx = (float)x + .5f - o->x, e = (dx * dx + dy * dy) * k;
                    int j = (int)e;
                    if (j < STEPS) row[x] += (t[j] + (t[j + 1] - t[j]) * v4(e - (float)j)) * a;
                }
                break;
            }
            case OP_SHINE: {
                const float (*t)[2] = shine_table[o->n];
                float k = STEPS / (o->r * o->r), rest = o->r * o->r - dy * dy;
                if (rest <= 0) break;
                float half = sqrtf(rest);
                int xa = MAX((int)ceilf(o->x - half - .5f), bx0), xb = MIN((int)floorf(o->x + half - .5f) + 1, bx1);
                for (int x = xa; x < xb; x++) {
                    float dx = (float)x + .5f - o->x, e = (dx * dx + dy * dy) * k;
                    int j = (int)e;
                    if (j >= STEPS) continue;
                    float f = e - (float)j, own = t[j][0] + (t[j + 1][0] - t[j][0]) * f, white = t[j][1] + (t[j + 1][1] - t[j][1]) * f;
                    row[x] += c * v4(own * o->a) + v4(white * o->a);
                }
                break;
            }
            case OP_SOFT:                                  /* what is too bright keeps its colour, where it would turn white */
                for (int x = bx0; x < bx1; x++) {
                    float m = MAX(row[x][0], MAX(row[x][1], row[x][2]));
                    if (m > KNEE) { float e = (m - KNEE) / (1 - KNEE); float top = KNEE + (1 - KNEE) * e / (1 + e); V4 q = row[x] * v4(top / m); row[x] = q + (v4(top) - q) * v4(m > 1 ? .8f * (m - 1) / (m + 1) : 0); }
                }
                break;
            case OP_AREA: draw_area(o, row, s->near, y, bx0, bx1); break;
            case OP_CELL: draw_cell(o, row, y, bx0, bx1); break;
            case OP_DISC:
                for (int x = bx0; x < bx1; x++) { float dx = (float)x + .5f - o->x, a = unit(o->r + .5f - sqrtf(dx * dx + dy * dy)) * o->a; if (a > 0) paint(&row[x], c, a, o->add); }
                break;
            case OP_MASK:                                  /* everything outside the circle */
                for (int x = bx0; x < bx1; x++) { float dx = (float)x + .5f - o->x, a = unit(sqrtf(dx * dx + dy * dy) - o->r + .5f); if (a > 0) paint(&row[x], c, a, false); }
                break;
            case OP_PIE:                                   /* a disc without a wedge; p, q: where the mouth points, s: half its angle */
                for (int x = bx0; x < bx1; x++) {
                    float dx = (float)x + .5f - o->x, u = dx * o->p + dy * o->q, v = fabsf(dy * o->p - dx * o->q);
                    float a = MIN(o->r - sqrtf(dx * dx + dy * dy), v * o->cx - u * o->cy) + .5f;
                    if (o->s < .02f) a = o->r - sqrtf(dx * dx + dy * dy) + .5f;
                    if (a > 0) paint(&row[x], c, unit(a) * o->a, false);
                }
                break;
            case OP_CORNER:                                /* a quarter of a disc; p, q: the signs of its side */
                for (int x = bx0; x < bx1; x++) {
                    float dx = (float)x + .5f - o->x, a = MIN(o->r - sqrtf(dx * dx + dy * dy), MIN(dx * o->p, dy * o->q)) + .5f;
                    if (a > 0) paint(&row[x], c, unit(a) * o->a, false);
                }
                break;
            case OP_SHEET: {                               /* a four-cornered plane; its sides are the pieces */
                float dx[4], dy4[4], at[4], area = 0;
                const Seg *g = &R.seg.v[o->first];
                for (int k = 0; k < 4; k++) area += g[k].x0 * g[k].y1 - g[k].x1 * g[k].y0;
                for (int k = 0; k < 4; k++) {
                    float ex = g[k].x1 - g[k].x0, ey = g[k].y1 - g[k].y0, l = (area < 0 ? -1 : 1) / MAX(hypotf(ex, ey), 1e-3f);
                    dx[k] = -ey * l; dy4[k] = ex * l; at[k] = ((float)y + .5f - g[k].y0) * dy4[k] - g[k].x0 * dx[k];
                }
                for (int x = bx0; x < bx1; x++) {
                    float a = 1;
                    for (int k = 0; k < 4; k++) a = MIN(a, ((float)x + .5f) * dx[k] + at[k] + .5f);
                    if (a > 0) paint(&row[x], c, a * o->a, o->add);
                }
                break;
            }
            case OP_BODY: case OP_RING: {                  /* inside mother or bud: filled up to clip_r, or a ring of light there */
                float ey = (float)y + .5f - o->cy;
                for (int x = bx0; x < bx1; x++) {
                    float dx = (float)x + .5f - o->x, d = sqrtf(dx * dx + dy * dy), a = 1;
                    if (o->r > 0) {
                        float ex = (float)x + .5f - o->cx;
                        a = unit(o->r + .5f - d);
                        if (a < 1 && o->cr > 0) a = MAX(a, unit(o->cr + .5f - sqrtf(ex * ex + ey * ey)));
                    }
                    if (a <= 0) continue;
                    if (o->kind == OP_BODY) a *= unit(o->clip_r + .5f - d) * o->a;
                    else { float e = fabsf(d - o->clip_r), l = 0; for (int k = 0; k < 3; k++) { if (k < 2 && o->alpha[k + 1] > 0) { float g = e / (o->half[k] + .5f); if (g < 1) { g = 1 - g * g; l += 1.5f * o->alpha[k] * g * g; } } else l += o->alpha[k] * unit(o->half[k] + .5f - e); } a *= l; }
                    if (a > 0) paint(&row[x], c, a, o->add);
                }
                break;
            }
            default: break;
            }
        }
    }
    if (R.light < 1) for (int i = 0; i < R.w * (y1 - y0); i++) s->light[i] = ground + (vmin1(s->light[i]) - ground) * v4(R.light);
    /* to 8 bits, with a little noise so that faint glows show no steps */
    for (int y = y0; y < y1; y++) {
        const V4 *row = s->light + (y - y0) * R.w;
        u32 *to = R.out + (size_t)y * (size_t)R.w, noise = (u32)y * 2654435761u + 12345;
        for (int x = 0; x < R.w; x++) {
            noise = noise * 1664525u + 1013904223u;
            V4 v = vmin1(row[x]) * v4(255) + v4((float)(noise >> 24) / 256.0f);
            to[x] = 0xff000000u | (u32)MIN((int)v[0], 255) << 16 | (u32)MIN((int)v[1], 255) << 8 | (u32)MIN((int)v[2], 255);
        }
    }
    scratch_put(s);
}
static void mix_job(void *ctx, int i) {                    /* the three pictures of a cell, in the strengths of this frame, as one */
    (void)ctx;
    const Mixed *m = &R.mixed.v[i];
    int p = CELL_P >> m->mip;
    const float *q = X.picture[m->mip] + (size_t)m->cell * (size_t)(p * p * PLANES);
    V4 *t = R.texel + m->at;
    V4 dic = { .62f * m->c, .82f * m->c, m->c, 0 };
    for (int k = 0; k < p * p; k++, q += PLANES) {
        V4 v = { q[0] * m->f, q[1] * m->f, q[2] * m->f, 0 };
        if (q[3] > 0) { float g = q[3], g2 = g * g; v += (V4){ .30f * g2, .56f * g * sqrtf(g), g, 0 } * v4(m->d); }
        t[k] = v + dic * v4(q[4]);
    }
}

/* ---- adding things to the frame ---- */
static void soften(void);
static void op_add(Op o) {
    if (o.x1 <= 0 || o.y1 <= 0 || o.x0 >= (float)R.w || o.y0 >= (float)R.h) return;
    PUSH(R.op, o);
}
static Op op_round(OpKind kind, double x, double y, double r, double a, Rgb c) {
    float e = (float)r + 1;
    return (Op){ .kind = kind, .x = (float)x, .y = (float)y, .r = (float)r, .a = (float)a, .colour = c, .x0 = (float)x - e, .y0 = (float)y - e, .x1 = (float)x + e, .y1 = (float)y + e };
}
static void soften(void) {
    if (R.softened) return;
    R.softened = true;
    op_add((Op){ .kind = OP_SOFT, .x1 = (float)R.w, .y1 = (float)R.h });
}
static void glow(double x, double y, double r, int colour, double a) {
    if (a <= .004 || r <= 0) return;
    Op o = op_round(OP_GLOW, x, y, r, MIN(a, 1), (Rgb){ 0, 0, 0 });
    int z = 0;
    while (z < SIZES - 1 && SIZE_PX[z] * 1.18f < (float)r) z++;
    o.first = colour; o.n = z;
    op_add(o);
}
/* a cell; k: pixels on the screen for one pixel of the image; f, d, c: strength of FISH, DAPI and DIC */
static void cell(int i, double x, double y, double k, double turn, double f, double d, double c) {
    if (f + d + c <= .004) return;
    int m = 0;
    while (m < MIPS - 1 && k * (1 << m) < .6) m++;
    const int *b = X.box[m][i];
    int p = CELL_P >> m;
    double z = k * (1 << m), e = hypot(MAX(p / 2 - b[0], b[2] - p / 2) + 1, MAX(p / 2 - b[1], b[3] - p / 2) + 1) * z;
    if (b[2] < b[0] || x + e <= 0 || y + e <= 0 || x - e >= R.w || y - e >= R.h) return;
    Mixed q = { i, m, (float)MIN(f, 1), (float)MIN(d, 1), (float)MIN(c, 1), R.texels };
    const Mixed *was = R.mixed.n ? &R.mixed.v[R.mixed.n - 1] : NULL;
    bool again = was && was->cell == i && was->mip == m && was->f == q.f && was->d == q.d && was->c == q.c;                  /* the same picture once more */
    Op o = op_round(OP_CELL, x, y, e, 1, (Rgb){ 0, 0, 0 });
    o.first = R.mixed.n - again; o.mip = m; o.cell = i; o.p = (float)(cos(turn) / z); o.q = (float)(sin(turn) / z);
    if (!again) { R.texels += (size_t)(p * p); PUSH(R.mixed, q); }
    op_add(o);
}
static void nucleus(double x, double y, double k, double a, double turn) {          /* of the chosen cell, on its own centre */
    const Cell *e = &X.cell[X.hero];
    double c = cos(turn) * k, q = sin(turn) * k;
    cell(X.hero, x - e->nx * c + e->ny * q, y - e->nx * q - e->ny * c, k, turn, 0, a, 0);
}
static double lx(double x) { return R.ox + x * R.s; }
static double ly(double y) { return R.oy + y * R.s; }
static void seg(double x0, double y0, double x1, double y1, double strength, double half) {
    Seg g = { (float)x0, (float)y0, (float)x1, (float)y1, (float)strength, (float)half };
    PUSH(R.seg, g);
}
static Pt along(const Pt *p, int n, double u) {
    double f = clamp01(u) * (n - 1);
    int i = MIN(n - 2, (int)f);
    f -= i;
    return (Pt){ (float)mix(p[i].x, p[i + 1].x, f), (float)mix(p[i].y, p[i + 1].y, f) };
}
static void piece(const Pt *p, int n, double from, double to) {                     /* a part of a line, from..to in 0..1, in the logo's units */
    if (n < 2 || to <= from) return;
    double a = clamp01(from) * (n - 1), b = clamp01(to) * (n - 1);
    Pt q = along(p, n, from);
    for (int i = (int)a + 1; i < b; i++) { seg(lx(q.x), ly(q.y), lx(p[i].x), ly(p[i].y), 1, 0); q = p[i]; }
    Pt e = along(p, n, to);
    seg(lx(q.x), ly(q.y), lx(e.x), ly(e.y), 1, 0);
}
static Op lines_from(int first, Rgb c, bool add) {         /* all pieces added since first */
    return (Op){ .kind = OP_LINES, .first = first, .n = R.seg.n - first, .colour = c, .add = add };
}
static void lines_add(Op o) {                              /* o.half and o.alpha are set */
    if (o.n <= 0) return;
    o.x0 = o.y0 = 1e9f; o.x1 = o.y1 = -1e9f;
    float pad = 0;
    for (int k = 0; k < 3; k++) if (o.alpha[k] > 0) pad = MAX(pad, o.half[k] + 1);
    for (int i = o.first; i < o.first + o.n; i++) {
        const Seg *g = &R.seg.v[i];
        float e = MAX(pad, g->half + 1);
        o.x0 = MIN(o.x0, MIN(g->x0, g->x1) - e); o.x1 = MAX(o.x1, MAX(g->x0, g->x1) + e);
        o.y0 = MIN(o.y0, MIN(g->y0, g->y1) - e); o.y1 = MAX(o.y1, MAX(g->y0, g->y1) + e);
    }
    op_add(o);
}

/* ================================================================================================= the logo */
static const Rgb PALE = { .886f, .945f, .902f }, INK = { 0, 0, 0 }, EDGE = { .071f, .459f, .769f }, DOT = { .929f, .110f, .141f },
                 CENTRE = { .965f, .624f, .506f }, EATS = { .090f, .631f, .294f }, NEON = { .235f, .549f, 1 }, WAVE = { .749f, .902f, 1 };
enum { ARC = 151 };
typedef struct { Pt m[ARC], b[ARC]; int mn, bn; double cx, cy, r; } Shape;              /* the two outlines; the circle of the bud */
typedef struct { double x, y, k; } Dot;
typedef struct { double x, y, dir, k, open; } Eater;                                    /* open: 0..1 */
typedef struct {
    double mother, bud, maze, fill, centre, glow, crumbs;                               /* how far each part is */
    Dot dot[16]; int dots;
    Eater eater[5]; int eaters;
} Logo;

static Shape shape(double size) {                          /* mother and bud as circles, each where it is not inside the other */
    Shape s = { .mn = 0 };
    double f = MIN(size, 1), a0;
    s.cx = mix(1290, LBX, f); s.cy = mix(521, LBY, f); s.r = size <= 0 ? 0 : RB * (size < 1 ? .12 + .88 * size : size);
    a0 = atan2(s.cy - LMY, s.cx - LMX);
    for (int i = 0; i < ARC; i++) {
        double a = a0 + TAU * i / (ARC - 1), x = LMX + RM * cos(a), y = LMY + RM * sin(a);
        if (hypot(x - s.cx, y - s.cy) > s.r) s.m[s.mn++] = (Pt){ (float)x, (float)y };
        a += PI; x = s.cx + s.r * cos(a); y = s.cy + s.r * sin(a);
        if (s.r > 0 && hypot(x - LMX, y - LMY) > RM - 6) s.b[s.bn++] = (Pt){ (float)x, (float)y };
    }
    return s;
}
static void maze(double m) {
    for (int i = 0; i < intro_header.walls; i++) {
        double a = X.list[i].start * .62, q = part(m, a, a + .38);
        if (q > 0) piece(X.list[i].p, X.list[i].n, 0, smooth(q));
    }
}
static double chew(double t, int i) { return .5 + .5 * cos(t * 9 + i * 1.7); }
static void dots_home(Logo *l, double k) {
    for (int i = 0; i < 11; i++) { Pt p = i < 5 ? ROUTE_DOT[i] : BUD_DOT[i - 5]; l->dot[l->dots++] = (Dot){ p.x, p.y, bounce(part(k * 1.8 - i * .07, 0, 1)) }; }
}
static void eaters_home(Logo *l, double k, double t) {
    for (int i = 0; i < 5; i++) l->eater[l->eaters++] = (Eater){ EATER[i][0], EATER[i][1], EATER[i][2] * TAU / 360, bounce(part(k * 1.6 - i * .12, 0, 1)), chew(t, i) };
}
static void marks(const Logo *l) {                         /* what lies in the maze */
    double s = R.s;
    if (l->centre > 0) {
        op_add(op_round(OP_DISC, lx(LMX), ly(LMY), 101 * l->centre * s, MIN(l->centre, 1), CENTRE));
        op_add(op_round(OP_DISC, lx(LMX), ly(LMY), 20 * l->centre * s, 1, DOT));
    }
    for (int i = 0; i < l->dots; i++) if (l->dot[i].k > 0) op_add(op_round(OP_DISC, lx(l->dot[i].x), ly(l->dot[i].y), 20 * l->dot[i].k * s, 1, DOT));
    if (l->crumbs > 0) for (int i = 0; i < 4; i++) {
        double m = 1.8 * (1 - bounce(l->crumbs));
        Op o = op_round(OP_CORNER, lx(CRUMB[i][0] + (CRUMB[i][0] - 465) * m), ly(CRUMB[i][1] + (CRUMB[i][1] - 412) * m), 19 * s, 1, DOT);
        o.p = CRUMB[i][2]; o.q = CRUMB[i][3];
        op_add(o);
    }
    for (int i = 0; i < l->eaters; i++) if (l->eater[i].k > 0) {
        const Eater *e = &l->eater[i];
        Op o = op_round(OP_PIE, lx(e->x), ly(e->y), 28 * e->k * s, 1, EATS);
        o.s = (float)(.78 * e->open); o.p = (float)cos(e->dir); o.q = (float)sin(e->dir); o.cx = cosf(o.s); o.cy = sinf(o.s);
        op_add(o);
    }
}
static void logo(const Logo *l, const Shape *sh) {
    soften();
    static const float W[3] = { 26, 11, 3.5f }, A[3] = { .10f, .22f, .95f };
    double s = R.s;
    if (l->fill < 1) {                                     /* glowing lines, as in a dark image */
        for (int pass = 0; pass < 3; pass++) {
            int first = R.seg.n;
            if (pass == 0) { if (l->maze > 0) maze(l->maze); }
            else if (pass == 1) piece(sh->m, sh->mn, .5 - l->mother / 2, .5 + l->mother / 2);
            else piece(sh->b, sh->bn, 0, l->bud);
            Op o = lines_from(first, NEON, true);
            for (int k = 0; k < 3; k++) { o.half[k] = (float)(W[k] * s * (pass ? 1.5 : 1)); o.alpha[k] = (float)(A[k] * l->glow); }
            lines_add(o);
        }
    }
    if (l->fill > 0) {                                     /* the logo in its own colours opens from the nucleus */
        double r = 1420 * l->fill;
        Op body = { .kind = OP_BODY, .x = (float)lx(LMX), .y = (float)ly(LMY), .r = (float)(RM * s), .cx = (float)lx(sh->cx), .cy = (float)ly(sh->cy), .cr = (float)(sh->r * s),
                    .clip_r = (float)(r * s), .a = 1, .colour = PALE, .x0 = (float)lx(LMX - RM) - 1, .y0 = (float)ly(MIN(LMY - RM, sh->cy - sh->r)) - 1,
                    .x1 = (float)lx(MAX(LMX + RM, sh->cx + sh->r)) + 1, .y1 = (float)ly(LMY + RM) + 1 };
        op_add(body);
        for (int pass = 0; pass < 2; pass++) {
            int first = R.seg.n;
            if (pass) { piece(sh->m, sh->mn, 0, 1); piece(sh->b, sh->bn, 0, 1); } else maze(l->maze);
            Op o = lines_from(first, pass ? EDGE : INK, false);
            o.half[0] = (float)((pass ? 7.5 : 5.5) * s); o.alpha[0] = 1;
            o.clip_x = body.x; o.clip_y = body.y; o.clip_r = body.clip_r;
            lines_add(o);
        }
        if (l->fill < 1) {
            body.kind = OP_RING; body.add = true; body.colour = WAVE;
            static const float RW[3] = { 45, 20, 6 }, RA[3] = { .18f, .35f, .9f };
            for (int k = 0; k < 3; k++) { body.half[k] = (float)(RW[k] * s); body.alpha[k] = (float)(RA[k] * (1 - l->fill * .5)); }
            op_add(body);
        }
    }
    marks(l);
}

/* "buddy", drawn with one line width; its bowls are little cells */
static double pen_x, pen_y;
static bool pen_down;
static double name_at;                                      /* how far the name is, 0..1: set for every frame */
static void pen(double x, double y) { if (pen_down) seg(pen_x, pen_y, x, y, 1, 0); pen_x = x; pen_y = y; pen_down = true; }
static void pen_arc(double x, double y, double r, double a, double b) { for (int i = 0; i <= 40; i++) { double e = mix(a, b, i / 40.0); pen(x + r * cos(e), y + r * sin(e)); } }
static void word(void) {
    soften();
    double k = name_at;
    if (k <= 0) return;
    static const char text[] = "buddy";
    double r = MIN(R.w * .046, R.h * .042), top = ly(1490), y = MIN(R.h - r * 2.6, top + (R.h - top) * .43), gap = r * .82, x = R.w / 2.0 - (10 * r + 4 * gap) / 2 + r;
    for (int i = 0; i < 5; i++, x += 2 * r + gap) {
        double q = smooth(part(k, i * .1, i * .1 + .6)), Y = y + r * (1 - q) * .8;
        if (q <= 0) continue;
        char c = text[i];
        int first = R.seg.n;
        pen_down = false;
        if (c == 'b') { pen(x - r, Y - 2.3 * r); pen(x - r, Y); pen_arc(x, Y, r, PI, PI + TAU * q); }
        if (c == 'd') { pen(x + r, Y - 2.3 * r); pen(x + r, Y); pen_arc(x, Y, r, 0, TAU * q); }
        if (c == 'u' || c == 'y') { pen(x - r, Y - r); pen_arc(x, Y, r, PI, 0); pen(x + r, Y - r); pen_down = false; pen(x + r, Y); pen(x + r, Y + r); }
        if (c == 'y') pen_arc(x, Y + r, r, 0, PI * .8);
        Op o = lines_from(first, PALE, false);
        o.half[0] = (float)(r * .21); o.alpha[0] = (float)q;
        lines_add(o);
        if (c == 'b' || c == 'd') {
            double dx = i == 2 ? -.1 * r : i == 3 ? .15 * r : 0, dy = i == 3 ? -.15 * r : 0;
            op_add(op_round(OP_DISC, x + dx, Y + dy, r * (i ? .24 : .42) * bounce(part(k, .5 + i * .08, .85 + i * .05)), q, i ? DOT : CENTRE));
        }
    }
}

/* ================================================================================================= 1. the dive */
typedef struct { double x, y, z, seen; } Seen;
typedef struct { double tx, ty, cx, cy, f, D, c, q, ct, st; } Camera;
static Seen project(const Camera *m, double x, double y, double z) {                  /* z: height above the slide; .z: pixels per image pixel, 0 behind us */
    double a = x - m->tx, b = y - m->ty, u = a * m->c - b * m->q, v = a * m->q + b * m->c, d = m->D - v * m->st - z * m->ct;
    if (d < 12) return (Seen){ 0, 0, 0, 0 };
    return (Seen){ m->cx + m->f * u / d, m->cy + m->f * (v * m->ct - z * m->st) / d, m->f / d, (1 - part(d, 380, 1500)) * part(d, 12, 45) };
}
static void dive(double t) {
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, k = smooth(part(t, 1.1, 3.6)), tilt = mix(1.13, 0, smooth(part(t, 1.0, 3.5))), roll = mix(h->rot - 2.3, h->rot, smooth(part(t, .2, 3.65)));
    double drift = 70 * (1 - slow_end(part(t, 0, 3.4)));
    Camera m = { .f = 1.15 * MIN(W, H * 1.25), .c = cos(roll), .q = sin(roll), .ct = cos(tilt), .st = sin(tilt) };
    m.D = exp(mix(log(m.f / (MIN(W, H * 1.4) / 330)), log(m.f / (RM / 33.5 * R.s)), k)) * (1 - .1 * sin(PI * part(t, 0, 2.4)));
    m.tx = mix(270, h->hero[0], k) + drift; m.ty = mix(250, h->hero[1], k) + drift * .6;
    m.cx = mix(W / 2, lx(LMX), k); m.cy = mix(H * .56, ly(LMY), k);
    double others = 1 - smooth(part(t, 3.2, 3.85)), chosen = 1 - smooth(part(t, 3.85, 4.4)), dic = smooth(part(t, 1.7, 2.7));
    /* the field, mirrored on all sides up to the horizon */
    for (int j = -2; j <= 1; j++) for (int i = -2; i <= 2; i++) for (int n = 0; n < h->cells; n++) {
        const Cell *e = &X.cell[n];
        bool middle = !i && !j, own = middle && (n == X.hero || n == X.hero_bud), flipped = (i & 1) || (j & 1);
        Seen p = project(&m, i * 512 + (i & 1 ? 512 - e->x : e->x), j * 512 + (j & 1 ? 512 - e->y : e->y), 0);
        double a = p.seen * (own ? chosen : others);
        if (p.z <= 0 || a <= .004) continue;
        int id = n + 31 * (i + 5 * j + 20);
        double t0 = .1 + .85 * pow(chance(id), .8), on = part(t, t0, t0 + .16), flash = 1 + 1.6 * (1 - part(t, t0 + .05, t0 + .5));
        double turn = flipped ? chance(id) * 6 : roll, c = cos(turn), q = sin(turn), f0 = 1.0 + .9 * chance(id + 7);
        if (on > 0 && e->nucleus) glow(p.x + (e->nx * c - e->ny * q) * p.z, p.y + (e->nx * q + e->ny * c) * p.z, p.z * 26 * flash * .8, BLUE, on * a * .42 * flash);
        cell(n, p.x, p.y, p.z, turn, a * part(t, f0, f0 + .8) * .8, on * a * (middle ? 1 : .9), middle ? a * dic * .42 : 0);
    }
    /* every spot that the program found in the field, at its own depth */
    double move = smooth(part(t, 3.75, 4.45)), gone = 1 - part(t, 4.25, 4.6);
    for (int i = 0; i < h->spots; i++) {
        const Spot *p = &X.spot[i];
        double on = part(t, p->t0, p->t0 + .07), left = p->own ? gone : others;
        if (on <= 0 || left <= 0) continue;
        Seen e = project(&m, p->x, p->y, (p->z - 19) * 1.7 * (p->own ? 1 - move : 1));
        if (e.z <= 0) continue;
        if (p->own && move > 0) {
            double u = smooth(clamp01(move * 1.5 - .5 * chance(i + 3))), swing = sin(PI * u) * 90 * (chance(i) - .5) * R.s;
            e.x = mix(e.x, lx(p->to.x), u) + swing; e.y = mix(e.y, ly(p->to.y), u) - swing;
        }
        double pop = 1 + 2.2 * (1 - part(t, p->t0 + .04, p->t0 + .32));
        glow(e.x, e.y, CLAMP(e.z * 3.1, 2.6 * R.dpr, 34 * R.dpr) * sqrt(pop), p->channel, on * e.seen * left * .9);
    }
    if (t > 2.9) {                                         /* the outline that the program found turns into the logo */
        Shape sh;
        if (t < 4.3) {
            double e = smooth(part(t, 3.7, 4.3));
            sh = (Shape){ .mn = HERO_M, .bn = HERO_B, .cx = LBX, .cy = LBY, .r = RB };
            for (int side = 0; side < 2; side++) for (int i = 0, n = side ? HERO_B : HERO_M; i < n; i++) {
                const float *arc = side ? h->bud_arc : h->mother_arc, *at = side ? h->bud : h->hero;
                double a = mix(arc[0], arc[1], (double)i / (n - 1)), r = side ? X.bud[i] : X.mother[i];
                Seen p = project(&m, at[0] + r * cos(a - h->rot), at[1] + r * sin(a - h->rot), 0);
                (side ? sh.b : sh.m)[i] = (Pt){ (float)mix((p.x - R.ox) / R.s, (side ? LBX : LMX) + (side ? RB : RM) * cos(a), e),
                                                (float)mix((p.y - R.oy) / R.s, (side ? LBY : LMY) + (side ? RB : RM) * sin(a), e) };
            }
        } else sh = shape(1);
        Logo l = { .mother = smooth(part(t, 2.95, 3.6)), .bud = smooth(part(t, 3.2, 3.75)), .maze = part(t, 3.75, 4.7), .fill = smooth(part(t, 4.25, 4.95)),
                   .centre = bounce(part(t, 4.0, 4.4)), .glow = 1, .crumbs = part(t, 4.7, 4.95) };
        dots_home(&l, part(t, 4.15, 4.8));
        eaters_home(&l, part(t, 4.4, 4.95), t);
        logo(&l, &sh);
    }
    word();
}

/* ================================================================================================= 2. FISH */
static Pt nose(double t) {
    double u = part(t, 1.0, 3.7);
    return (Pt){ (float)(R.w * mix(.68, .80, smooth(u)) - R.w * .05 * cos(t * 1.5)), (float)(R.h * .47 + R.h * .075 * sin(t * 1.9 + .6)) };
}
static void fish(double t) {
    double W = R.w, H = R.h, L = MIN(W * .56, H * 1.08), big = MAX(W, H), s = R.s;
    Pt n = nose(t), n2 = nose(t + .05);
    double dir = atan2(n2.y - n.y, MAX(n2.x - n.x, .02 * W) * 1.5) * .8, coil = smooth(part(t, 3.35, 4.65)), cd = cos(dir), sd = sin(dir);
    double ex = mix(n.x + L * (-.15 * cd + .045 * sd), lx(LMX), coil), ey = mix(n.y + L * (-.15 * sd - .045 * cd), ly(LMY), coil);       /* the eye */
    /* yeast cells drift past like bubbles */
    double by = smooth(part(t, .9, 1.8)) * (1 - smooth(part(t, 3.5, 4.4)));
    if (by > 0) for (int i = 0; i < 26; i++) {
        double near = .35 + 1.5 * chance(i + 60) * chance(i + 60), x = fmod(fmod(chance(i) * 1.5 - .16 * near * t * 1.4, 1.5) + 1.5, 1.5) - .25, y = chance(i + 9) + .012 * sin(t * 2 + i);
        double a = by * (near > 1.1 ? .16 : .34);
        cell(X.whole[(int)(chance(i + 21) * X.wholes)], x * W, y * H, near * big / 1000, chance(i) * 6 + t * .15 * (chance(i + 2) - .5), 0, a * 1.7, a);
    }
    double field = big * 1.05 * (1 + .06 * t), gone = 1 - part(t, 4.75, 5.1);
    if (gone > 0) for (int i = 0; i < X.scales; i++) {
        const Scale *p = &X.fish[i];
        double t0 = .05 + .5 * chance(i + 5), on = part(t, t0, t0 + .1);
        if (on <= 0) continue;
        double g0 = .75 + .45 * chance(i + 77), e = smooth(part(t, g0, g0 + 1.15));
        double u = -p->x, py = p->y + (.012 + .125 * u * u) * sin(u * 4.6 - t * 8.2);                 /* its place in the swimming fish */
        double x = n.x + L * (p->x * cd - py * sd), y = n.y + L * (p->x * sd + py * cd);
        if (e < 1) {                                       /* on its way from the image, along a curve */
            double ax = W / 2 + p->from.x * field, ay = H / 2 + p->from.y * field, w = sin(PI * e) * .22 * L, d = atan2(y - ay, x - ax);
            x = mix(ax, x, e) - sin(d) * w; y = mix(ay, y, e) + cos(d) * w;
        }
        double c0 = 3.35 + .55 * (-p->x / 1.14), q = smooth(part(t, c0, c0 + .95));
        if (q > 0) {                                       /* winds around the eye, into its wall */
            double r0 = hypot(x - ex, y - ey), a0 = atan2(y - ey, x - ex), da = fmod(fmod(p->angle - a0, TAU) + TAU, TAU) + (p->radius > 380 ? TAU : 0);
            double r = mix(r0, p->radius * s, q), a = a0 + da * q;
            x = ex + r * cos(a); y = ey + r * sin(a);
        }
        double twinkle = .72 + .28 * sin(t * 7 + i * 2.4), pop = 1 + 1.6 * (1 - part(t, t0 + .05, t0 + .4));
        double size = MAX(L * .0165, 3.4 * R.dpr) * mix(.8 + .5 * chance(i + 8), .8, q) * sqrt(pop) * mix(.8, 1, e);
        glow(x, y, size, p->colour, on * gone * twinkle * mix(1, .8, q));
        if (i % 5 == 0) glow(x, y, size * 6, p->colour, on * gone * .13 * e * (1 - q));
    }
    double ea = smooth(part(t, .5, 1.3)) * (1 - part(t, 4.5, 4.9)), er = mix(L * .055, 150 * s, coil);
    glow(ex, ey, er * 2.1, BLUE, ea * .7);
    nucleus(ex, ey, er / 13, ea, t * .6);
    if (t > 4) {
        Shape sh = shape(bounce(part(t, 4.5, 5.15)));
        Logo l = { .mother = smooth(part(t, 4.1, 4.85)), .bud = smooth(part(t, 4.5, 5.05)), .maze = part(t, 4.15, 5.0), .fill = smooth(part(t, 4.85, 5.55)),
                   .centre = bounce(part(t, 4.55, 4.95)), .glow = 1, .crumbs = part(t, 5.3, 5.55) };
        dots_home(&l, part(t, 4.9, 5.5));
        eaters_home(&l, part(t, 5.05, 5.6), t);
        logo(&l, &sh);
    }
    word();
}

/* ================================================================================================= 3. the escape */
static double run_at(double t, double t0, double length, double end) {                /* how far an mRNA is along the route */
    double q = part(t, t0, t0 + length);
    return CLAMP(end * (q < .5 ? 1.8 * q * q + .1 * q : 1 - pow(1 - q, 1.5) * 1.32), 0, end);
}
/* along a way through the maze, with round corners */
static Pt round_along(const Path *w, double u) {
    double x = 0, y = 0;
    for (int i = -3; i <= 3; i++) { Pt p = along(w->p, w->n, u + i * .0016); x += p.x; y += p.y; }
    return (Pt){ (float)(x / 7), (float)(y / 7) };
}
static void escape(double t) {
    const Path *way = &X.list[intro_header.walls];
    double s0 = R.s, ox0 = R.ox, oy0 = R.oy, back = smooth(part(t, .5, 2.7)), hx = mix(R.w / 2.0, lx(LMX), back), hy = mix(R.h / 2.0, ly(LMY), back);
    double s = R.s = s0 * exp(mix(log(3.4), 0, back));     /* starts close to the nucleus */
    R.ox = hx - LMX * s; R.oy = hy - LMY * s;
    double pulse = 1 + .09 * sin(t * 7) * (1 - part(t, 3, 4)), in = slow_end(part(t, .05, .6)), a = in * (1 - part(t, 4.55, 4.95));
    glow(hx, hy, 330 * s * pulse * in, BLUE, a * .75);
    nucleus(hx, hy, 9.5 * s * pulse, a, -.7 + t * .1);
    for (int i = 0; i < 3; i++) {
        double e = part(t, .55 + i * .22, 1.75 + i * .22), r = mix(110, 800, slow_end(e)) * s, w = 13 * s * (1 - e);
        if (e <= 0 || e >= 1) continue;
        Op o = op_round(OP_RING, hx, hy, r + w, 1, (Rgb){ .302f, .553f, 1 });
        o.r = 0; o.clip_r = (float)r; o.half[0] = (float)w; o.alpha[0] = (float)(.35 * (1 - e)); o.add = true;
        op_add(o);
    }
    Logo top = { .crumbs = part(t, 3.95, 4.25) };
    int first = R.seg.n;
    struct { double from, to; } tail[12]; int tails = 0;
    const double start = 1.15, run = 2.75, eaten = 3.95;
    for (int i = 0; i < 11; i++) {                         /* six reach the bud, five stay behind at their place in the logo */
        double t0 = start + i * .085, end = i < 6 ? 1 : X.stop[i - 6], length = run * mix(.45, 1, end);
        Pt home = i < 6 ? BUD_DOT[i] : ROUTE_DOT[X.stop_at[i - 6]];
        if (t < t0) continue;
        double u = run_at(t, t0, length, end), o = part(t, t0 + length - .02, t0 + length + .55), e = o > 0 ? bounce(o) : 0, v = u - run_at(t - .16, t0, length, end);
        Pt p = round_along(way, u);
        top.dot[top.dots++] = (Dot){ mix(p.x, home.x, e), mix(p.y, home.y, e), bounce(part(t, t0, t0 + .2)) };
        if (v > .0005) { tail[tails].from = MAX(0, u - MIN(v, .075)); tail[tails++].to = u; }
    }
    double q0 = start + .5;
    if (t > q0 && t < eaten) {                             /* one does not make it */
        double u = X.eaten * slow_end(part(t, q0, eaten - .25));
        Pt p = round_along(way, u);
        top.dot[top.dots++] = (Dot){ p.x, p.y, 1 };
        tail[tails].from = MAX(0, u - .02 * (1 - part(t, q0, eaten - .3))); tail[tails++].to = u;
    }
    for (int i = 0; i < 5; i++) {
        const Path *r = &X.list[intro_header.walls + 1 + i];
        double from = 1.7 + i * .12, q = part(t, from, eaten + (i ? .15 * i : -.03)), u = 1 - pow(1 - q, 1.6), last = smooth(part(q, .9, 1)), home = EATER[i][2] * TAU / 360;
        Pt p = along(r->p, r->n, u), p2 = along(r->p, r->n, u + .012);
        double d = u > .985 ? atan2(r->p[r->n - 1].y - r->p[r->n - 3].y, r->p[r->n - 1].x - r->p[r->n - 3].x) : atan2(p2.y - p.y, p2.x - p.x), turn = atan2(sin(home - d), cos(home - d));
        top.eater[top.eaters++] = (Eater){ mix(p.x, EATER[i][0], last), mix(p.y, EATER[i][1], last), d + turn * last, bounce(part(t, from - .2, from + .1)), q < 1 ? .5 + .5 * cos(t * 26 + i) : chew(t, i) };
    }
    double b = part(t, 3.45, 4.15), size = b >= 1 ? 1 : b <= 0 ? 0 : MAX(0, smooth(b) + .06 * sin(b * 22) * (1 - b));
    Shape sh = shape(size);
    Logo l = { .mother = smooth(part(t, 1.1, 2.1)), .bud = size > 0, .maze = part(t, .55, 1.95), .fill = smooth(part(t, 4.75, 5.45)), .centre = bounce(part(t, 4.5, 4.95)), .glow = .8 };
    logo(&l, &sh);
    first = R.seg.n;
    enum { BITS = 16 };
    for (int i = 0; i < tails; i++) for (int j = 0; j < BITS; j++) {                   /* comet tails: thinner and fainter to the end */
        double f = (j + 1.0) / BITS;
        Pt p = round_along(way, mix(tail[i].from, tail[i].to, (double)j / BITS)), e = round_along(way, mix(tail[i].from, tail[i].to, f));
        seg(lx(p.x), ly(p.y), lx(e.x), ly(e.y), f * f, (4 + 12 * f) * s);
    }
    Op o = lines_from(first, (Rgb){ 1, .27f, .22f }, true);
    o.kind = OP_TRAIL; o.a = .75f;
    lines_add(o);
    for (int i = 0; i < top.dots; i++) glow(lx(top.dot[i].x), ly(top.dot[i].y), 95 * s * top.dot[i].k, RED, .75 * (1 - l.fill));
    marks(&top);
    R.s = s0; R.ox = ox0; R.oy = oy0;
    word();
}

/* ================================================================================================= the later films
   u: the moment in the story (the logo starts at about 1); t: the clock of the eaters in the logo, that runs on at the pace of the first films */
static void finish(double u, double at, double t) {        /* the logo builds up from the moment at */
    soften();
    if (u < at) return;
    Shape sh = shape(1);
    Logo l = { .mother = smooth(part(u, at, at + .2)), .bud = smooth(part(u, at + .08, at + .24)), .maze = part(u, at, at + .27), .fill = smooth(part(u, at + .2, at + .44)),
               .centre = bounce(part(u, at + .1, at + .24)), .glow = 1, .crumbs = part(u, at + .36, at + .46) };
    dots_home(&l, part(u, at + .18, at + .42));
    eaters_home(&l, part(u, at + .24, at + .46), t);
    logo(&l, &sh);
}

/* 4. one cell becomes two, four, eight ... until the colony has the shape of the logo */
typedef struct { double x, y, r, k, turn, t0; int cell, from; } Member;
enum { MEMBERS = 128 };
static struct { Member m[MEMBERS]; int n, good[64], goods; double reach[64]; } colony_plan;                    /* good: whole cells with a nucleus */
static void plan_colony(void) {
    const double STEP = 148;
    double sorted[64], *reach = colony_plan.reach;
    int cells = intro_header.cells, n = 0, born[MEMBERS];
    int *good = colony_plan.good, goods = 0;
    Member *m = colony_plan.m;
    for (int i = 0; i < cells; i++) {                      /* how large each cell is, so that all fit next to each other */
        const float *q = X.picture[0] + (size_t)i * CELL_P * CELL_P * PLANES;
        int lit = 0;
        for (int k = 0; k < CELL_P * CELL_P; k++) lit += q[k * PLANES + 4] > .0386f;
        double r = sqrt(lit / PI);
        reach[i] = r;
        int j = i;
        while (j > 0 && sorted[j - 1] > r) { sorted[j] = sorted[j - 1]; j--; }
        sorted[j] = r;
    }
    for (int i = 0; i < cells; i++) {
        const Cell *c = &X.cell[i];
        if (c->x > 48 && c->x < 464 && c->y > 48 && c->y < 464 && i != X.hero_bud && c->nucleus && reach[i] > sorted[cells / 2] * .72) good[goods++] = i;
    }
    for (int j = -8; j <= 8; j++) for (int i = -9; i <= 14; i++) {
        double x = LMX + (i + (j & 1) / 2.0) * STEP, y = LMY + j * STEP * .866, r = hypot(x - LMX, y - LMY);
        if ((r >= RM - 40 && hypot(x - LBX, y - LBY) >= RB - 45) || n == MEMBERS) continue;
        int k = n++;
        while (k > 0 && m[k - 1].r > r + 1e-6) { m[k] = m[k - 1]; k--; }             /* from the middle outwards */
        m[k] = (Member){ .x = x, .y = y, .r = r };
    }
    for (int i = 0; i < n; i++) {
        int round = 0;
        while (1 << round <= i) round++;
        born[i] = round;
        m[i].cell = goods ? good[(int)(chance(i + 3) * goods)] : 0;
        m[i].turn = chance(i + 17) * 6; m[i].k = 66 / MAX(12, reach[m[i].cell]);
        double near = 1e9;
        for (int k = 0; k < i; k++) if (born[k] < round) { double d = hypot(m[k].x - m[i].x, m[k].y - m[i].y); if (d < near - 1e-6) { near = d; m[i].from = k; } }
        m[i].t0 = i ? .02 + .125 * (round - 1) + .05 * chance(i + 44) : -1;
    }
    colony_plan.n = n; colony_plan.goods = goods;
}
static void colony(double u, double t) {
    if (!colony_plan.n) plan_colony();
    double s0 = R.s, ox0 = R.ox, oy0 = R.oy, k = smooth(part(u, .05, .92)), hx = mix(R.w / 2.0, lx(LMX), k), hy = mix(R.h / 2.0, ly(LMY), k), gone = 1 - smooth(part(u, 1.05, 1.28));
    double s = R.s = s0 * exp(mix(log(3.4), 0, k));
    R.ox = hx - LMX * s; R.oy = hy - LMY * s;
    if (gone > 0) for (int i = 0; i < colony_plan.n; i++) {
        const Member *c = &colony_plan.m[i], *from = &colony_plan.m[c->from];
        if (u < c->t0) continue;
        double b = i ? bounce(part(u, c->t0, c->t0 + .2)) : 1, size = i ? .25 + .75 * b : 1, x = lx(mix(from->x, c->x, b)), y = ly(mix(from->y, c->y, b));
        double on = gone * part(u, c->t0, c->t0 + .06) * (i ? 1 : part(u, 0, .1)), flash = 1 + 1.4 * (1 - part(u, c->t0, c->t0 + .22));
        glow(x, y, 60 * s * size * flash, BLUE, on * .35 * flash);
        cell(c->cell, x, y, c->k * s * size, c->turn, on * .7, on * .75, on * .34);
    }
    R.s = s0; R.ox = ox0; R.oy = oy0;
    finish(u, .98, t);
}

/* 5. what buddy does with an image: a stack of focal planes, scanned and put together as one */
static void stack(double u, double t) {
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, fall = smooth(part(u, .6, .82)), k = smooth(part(u, .66, 1.06)), tilt = mix(1.08, 0, smooth(part(u, .58, .95))), roll = mix(h->rot - 1.2 + .2 * u, h->rot, smooth(part(u, .5, 1.05)));
    Camera m = { .f = 1.15 * MIN(W, H * 1.25), .c = cos(roll), .q = sin(roll), .ct = cos(tilt), .st = sin(tilt), .tx = mix(256, h->hero[0], k), .ty = mix(256, h->hero[1], k),
                 .cx = mix(W / 2, lx(LMX), k), .cy = mix(H / 2, ly(LMY), k) };
    m.D = exp(mix(log(m.f / (MIN(W, H * 1.3) / 760)), log(m.f / (RM / 33.5 * R.s)), k));
    double tall = 330 * (1 - fall), sheet = mix(.62, -.62, part(u, .06, .58)), others = 1 - smooth(part(u, .84, 1.0)), own = 1 - smooth(part(u, 1.02, 1.2)), flash = part(u, .74, .82) * (1 - part(u, .82, 1.0));
    double planes = others * part(u, 0, .12);
    static const double CORNER[4][2] = { { 0, 0 }, { 512, 0 }, { 512, 512 }, { 0, 512 } };
    for (int i = 0; i < 10; i++) {                         /* nine planes, and the sheet of light */
        bool light = i == 9;
        if (planes <= 0 || (light && u >= .62)) continue;
        double z = light ? sheet : (i - 4) / 8.0, lit = MAX(0, 1 - fabs(z - sheet) * 9), a = (z > -.49 ? 1 - .92 * fall : 1) * planes * (.28 + .9 * lit + flash), wide = (1 + lit) * R.dpr;
        int first = R.seg.n;
        Seen p[4];
        bool seen = true;
        for (int c = 0; c < 4; c++) { p[c] = project(&m, CORNER[c][0], CORNER[c][1], z * tall); seen = seen && p[c].z > 0; }
        if (!seen) continue;
        for (int c = 0; c < 4; c++) seg(p[c].x, p[c].y, p[(c + 1) % 4].x, p[(c + 1) % 4].y, 1, 0);
        Op o = lines_from(first, light ? (Rgb){ .498f, .706f, 1 } : (Rgb){ .302f, .553f, 1 }, true);
        if (light) { o.kind = OP_SHEET; o.a = (float)(.13 * planes); }
        else { o.half[0] = (float)(3.5 * wide); o.alpha[0] = (float)MIN(1, a * .12); o.half[1] = (float)(.8 * wide); o.alpha[1] = (float)MIN(1, a * .8); }
        lines_add(o);
    }
    for (int n = 0; n < h->cells; n++) {
        const Cell *e = &X.cell[n];
        double z = (chance(n + 60) - .5) * .5, a = n == X.hero || n == X.hero_bud ? own : others, on = part(-sheet, -z - .03, -z + .03);
        Seen p = project(&m, e->x, e->y, z * tall);
        if (a <= 0 || p.z <= 0) continue;
        if (e->nucleus) glow(p.x + (e->nx * m.c - e->ny * m.q) * p.z, p.y + (e->nx * m.q + e->ny * m.c) * p.z, p.z * 24, BLUE, on * a * .45);
        cell(n, p.x, p.y, p.z, roll, a * fall * .8, on * a, a * fall * .4);
    }
    for (int i = 0; i < h->spots; i++) {
        const Spot *p = &X.spot[i];
        double a = X.spot[i].lost ? 0 : p->own ? 1 - part(u, 1.12, 1.24) : others, z = CLAMP((p->z - 20) / 19.0 + (chance(i + 5) - .5) * .12, -.5, .5), on = part(-sheet, -z - .03, -z + .03);
        if (a <= 0 || on <= 0) continue;
        Seen e = project(&m, p->x, p->y, z * tall);
        if (e.z <= 0) continue;
        double lit = MAX(0, 1 - fabs(z - sheet) * 7), late = .06 * chance(i), q = p->own ? smooth(part(u, .98 + late, 1.14 + late)) : 0;
        glow(mix(e.x, lx(p->to.x), q), mix(e.y, ly(p->to.y), q), CLAMP(e.z * 3.6, 4 * R.dpr, 34 * R.dpr) * (1 + 1.1 * lit + .5 * flash), p->channel, on * a * .9);
    }
    finish(u, 1.02, t);
}

/* 6. at the microscope: find the focus, then one filter after the other, then a stronger objective */
static Pt in_hero(const Spot *p, double k) {               /* where a spot of the chosen cell is, when that cell has the size of the logo */
    double x = p->x - intro_header.hero[0], y = p->y - intro_header.hero[1], c = cos(intro_header.rot), q = sin(intro_header.rot);
    return (Pt){ (float)(lx(LMX) + (x * c - y * q) * k), (float)(ly(LMY) + (x * q + y * c) * k) };
}
static bool in_bud(const Spot *p) {
    const IntroHeader *h = &intro_header;
    return hypot(p->x - h->bud[0], p->y - h->bud[1]) < hypot(p->x - h->hero[0], p->y - h->hero[1]) - 8;
}
static void scope(double u, double t) {
    static const double CLICK[4] = { .38, .47, .56, .65 };
    static const Rgb TINT[4] = { { .275f, .510f, 1 }, { .235f, 1, .471f }, { 1, .769f, .157f }, { 1, .275f, .922f } };
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, s = R.s, go = smooth(part(u, .70, 1.06)), wide = .455 * MIN(W, H), rim = mix(wide, RM * s, go), cx = mix(W / 2, lx(LMX), go), cy = mix(H / 2, ly(LMY), go), kk = RM / 33.5 * s;
    double z = exp(mix(log(wide / 236), log(kk), go)), aim = smooth(part(u, .68, .96)), tx = mix(256, h->hero[0], aim), ty = mix(256, h->hero[1], aim), roll = mix(h->rot - .4, h->rot, smooth(part(u, .66, 1.06))), c = cos(roll), q = sin(roll);
    double focus = u < .2 ? 30 * (1 - smooth(u / .2)) : u < .27 ? -8 * smooth((u - .2) / .07) : -8 * (1 - smooth(part(u, .27, .36))), soft = fabs(focus) * z;       /* a little too far, then back */
    double out = 1 - smooth(part(u, 1.04, 1.22)), dic = mix(.8, .3, part(u, .37, .43)), lamp = part(u, 0, .1) * (1 - part(u, .36, .42)) * 62 / 255, flash[4];
    Op o = op_round(OP_DISC, cx, cy, rim, out, (Rgb){ (float)(lamp * .8), (float)(lamp * .95), (float)lamp });
    o.add = true;
    if (lamp > 0) op_add(o);
    for (int i = 0; i < 4; i++) {
        flash[i] = part(u, CLICK[i], CLICK[i] + .02) * (1 - part(u, CLICK[i] + .02, CLICK[i] + .16));
        o.colour = TINT[i]; o.a = (float)((i == 2 ? .08 : .13) * flash[i]);
        if (o.a > 0) op_add(o);
    }
    double dapi = part(u, .38, .41);
    int copies = soft < .8 ? 1 : (int)MIN(22, 5 + soft * 800 / MIN(W, H));                       /* out of focus: many faint pictures next to each other */
    for (int n = 0; n < h->cells; n++) {
        const Cell *e = &X.cell[n];
        double a = e->x - tx, b = e->y - ty, x = cx + (a * c - b * q) * z, y = cy + (a * q + b * c) * z;
        if ((n == X.hero_bud && u > .97) || hypot(x - cx, y - cy) > rim + 50 * z) continue;
        if (dapi > 0 && e->nucleus) glow(x + (e->nx * c - e->ny * q) * z, y + (e->nx * q + e->ny * c) * z, z * 24 * (1 + flash[0]), BLUE, dapi * out * (.4 + .5 * flash[0]));
        if (copies == 1) cell(n, x, y, z, roll, out * .75 * part(u, .47, .72), dapi * out, dic * out);
        else for (int i = 0; i < copies; i++) { double r = soft * sqrt(i / (copies - 1.0)); cell(n, x + r * cos(i * 2.4), y + r * sin(i * 2.4), z, roll, 0, 0, dic * out * 1.25 / copies); }
    }
    double pop = bounce(part(u, .97, 1.14));
    for (int own = 0; own < 2; own++) {
        if (own) {                                         /* nothing to see outside the eyepiece, until the bud comes out of it */
            Op m = op_round(OP_MASK, cx, cy, rim, 1, (Rgb){ 3 / 255.0f, 4 / 255.0f, 8 / 255.0f });
            m.x0 = m.y0 = 0; m.x1 = (float)W; m.y1 = (float)H;
            op_add(m);
            if (pop > 0) cell(X.hero_bud, mix(lx(1290), lx(LBX), pop), mix(ly(521), ly(LBY), pop), kk * pop, h->rot, out * .75, out, out * .3);
        }
        for (int i = 0; i < h->spots; i++) {
            const Spot *p = &X.spot[i];
            double t0 = CLICK[p->channel + 1] + .05 * chance(i), on = part(u, t0, t0 + .02), late = .06 * chance(i);
            if (X.spot[i].lost || p->own != (own == 1) || on <= 0 || (own && in_bud(p) && u <= 1.03)) continue;
            double a = p->x - tx, b = p->y - ty, x = cx + (a * c - b * q) * z, y = cy + (a * q + b * c) * z, go_home = own ? smooth(part(u, 1.02 + late, 1.18 + late)) : 0;
            if (!own && hypot(x - cx, y - cy) > rim) continue;
            glow(mix(x, lx(p->to.x), go_home), mix(y, ly(p->to.y), go_home), CLAMP(z * 3.4, 4 * R.dpr, 34 * R.dpr) * (1 + 1.3 * (1 - part(u, t0, t0 + .13))), p->channel, on * .9 * (own ? 1 - part(u, 1.14, 1.26) : out));
        }
    }
    double ring = part(u, 0, .08) * (1 - part(u, 1.02, 1.12)), ticks = ring * (1 - part(u, .8, .92));
    if (ring > 0) {
        Op e = op_round(OP_RING, cx, cy, rim + 6 * R.dpr, 1, NEON);
        e.r = 0; e.clip_r = (float)rim; e.add = true;
        e.half[0] = (float)(4.5 * R.dpr); e.alpha[0] = (float)(.10 * ring); e.half[1] = (float)(.9 * R.dpr); e.alpha[1] = (float)(.75 * ring);
        op_add(e);
    }
    if (ticks > 0) {                                       /* the scale around it turns with the focus */
        int first = R.seg.n;
        for (int i = 0; i < 90; i++) {
            double a = i * TAU / 90 + focus * .018, r1 = rim + 7 * R.dpr, r2 = r1 + (i % 5 ? 6 : 13) * R.dpr;
            seg(cx + r1 * cos(a), cy + r1 * sin(a), cx + r2 * cos(a), cy + r2 * sin(a), 1, 0);
        }
        Op l = lines_from(first, NEON, true);
        l.half[0] = (float)(.7 * R.dpr); l.alpha[0] = (float)(.6 * ticks);
        lines_add(l);
    }
    finish(u, 1.04, t);
}

/* 7. a cell divides: the bud grows, the nucleus stretches through the neck and one half stays on each side */
static void division(double u, double t) {
    if (!colony_plan.n) plan_colony();
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, s0 = R.s, ox0 = R.ox, oy0 = R.oy, out = 1 - smooth(part(u, 1.04, 1.24)), view = smooth(part(u, .1, .9)), hx = mix(W / 2, lx(LMX), view), hy = mix(H / 2, ly(LMY), view);
    double s = R.s = s0 * mix(1.75, 1, view);
    R.ox = hx - LMX * s; R.oy = hy - LMY * s;
    double kk = RM / 33.5 * s, D = hypot(LBX - LMX, LBY - LMY), ux = (LBX - LMX) / D, uy = (LBY - LMY) / D, far = part(u, 0, .12) * (1 - part(u, .85, 1.05));
    for (int i = 0; i < 26 && colony_plan.goods; i++) {    /* its neighbours, out of focus; none where the bud will be */
        double a = i * 2.4 + .4, r = .40 + .42 * i / 26, away = mix(1.25, 1, view), dx = r * cos(a) * MAX(W, H * .8), dy = r * sin(a) * MAX(H, W * .6) * 1.12;
        if (hypot(W / 2 + dx - (ox0 + LBX * s0), H / 2 + dy - (oy0 + LBY * s0)) < 720 * s0) continue;
        cell(colony_plan.good[(int)(chance(i + 71) * colony_plan.goods)], W / 2 + dx * away, H / 2 + dy * away, kk * (.3 + .14 * chance(i + 5)), a, far * .3, far * .5, far * .22);
    }
    double grown = smooth(part(u, .06, .7)), size = mix(.10, 1, grown) * (1 + .05 * sin(u * 12) * (1 - part(u, .6, .9))), on = part(u, 0, .12) * out, place = mix(RM * .86, D, grown);
    cell(X.hero_bud, lx(LMX + ux * place), ly(LMY + uy * place), kk * size, h->rot, on * .75 * part(u, .2, .6), 0, on * .5 * part(u, .04, .1));
    cell(X.hero, lx(LMX), ly(LMY), kk * (1 + .012 * sin(u * 7)), h->rot, on * .6, 0, on * .5);
    /* the nucleus goes to the neck, stretches and divides: a and b are the places of its halves on the line from mother to bud */
    double near = smooth(part(u, .3, .56)) * RM * .62, sep = smooth(part(u, .54, .9)), a = near * (1 - sep), b = mix(near, D, sep), pull = sin(PI * part(u, .5, .86)), nr = kk * mix(1.15, .92, sep), bright = on * (1 + .3 * pull);
    if (pull > 0) for (int i = 0; i <= 30; i++) {
        double f = i / 30.0, w = 2 * f - 1, d = mix(a, b, f);
        glow(lx(LMX + ux * d), ly(LMY + uy * d), kk * mix(3.4 + 7 * (1 - sep), 13, w * w), BLUE, on * .34 * pull);
    }
    for (int i = 0; i < (sep > 0 ? 2 : 1); i++) {
        double d = i ? b : a, k = i ? mix(1, .82, sep) : 1, x = lx(LMX + ux * d), y = ly(LMY + uy * d);
        glow(x, y, nr * 25 * k, BLUE, bright * .42);
        nucleus(x, y, nr * k, bright * (sep > 0 ? mix(.36, .72, part(sep, 0, .4)) : .72), h->rot + d / RM);
    }
    for (int i = 0; i < h->spots; i++) {                   /* mRNAs: made in the mother; some travel through the neck into the bud */
        const Spot *p = &X.spot[i];
        double t0 = .06 + .34 * chance(i + 2), born = part(u, t0, t0 + .03), late = .06 * chance(i), q = smooth(part(u, 1.0 + late, 1.16 + late));
        if (!p->own || born <= 0) continue;
        Pt e = in_hero(p, kk);
        double x = e.x, y = e.y;
        if (in_bud(p)) {
            double v0 = .3 * chance(i + 6), v = smooth(part(u, .34 + v0, .62 + v0)), r = 330 * sqrt(chance(i + 31)), w = chance(i + 32) * TAU, k0 = (1 - v) * (1 - v), k1 = 2 * v * (1 - v);
            x = k0 * lx(LMX + r * cos(w)) + k1 * lx(LMX + ux * RM * .97) + v * v * x;
            y = k0 * ly(LMY + r * sin(w)) + k1 * ly(LMY + uy * RM * .97) + v * v * y;
        }
        x += sin(u * 11 + i * 1.7) * 9 * s; y += cos(u * 9 + i * 2.9) * 9 * s;
        glow(mix(x, lx(p->to.x), q), mix(y, ly(p->to.y), q), 12 * R.dpr * mix(1.3, 1, view) * (1 + 1.4 * (1 - part(u, t0, t0 + .15))), p->channel, born * (1 - part(u, 1.12, 1.24)));
    }
    R.s = s0; R.ox = ox0; R.oy = oy0;
    finish(u, 1.0, t);
}

/* ---- what the last ten films share ---- */
typedef struct { double x, y; } At;
typedef struct { double z, roll, c, q, go, tx, ty, cx, cy; } View;
static Rgb hex(u32 v) { return (Rgb){ (float)(v >> 16 & 255) / 255, (float)(v >> 8 & 255) / 255, (float)(v & 255) / 255 }; }
static const Rgb SPOT_RGB[3] = { { .235f, 1, .471f }, { 1, .769f, .157f }, { 1, .275f, .922f } };
static double tau_near(double a) { return atan2(sin(a), cos(a)); }

/* from an overview of the image to the chosen cell in the place of the logo, between the moments a and b; z0: pixels for one image pixel at the start */
static View close_up(double u, double a, double b, double z0, double turn, double mid) {
    const IntroHeader *h = &intro_header;
    double go = smooth(part(u, a, b)), aim = smooth(part(u, a, a + (b - a) * .72));
    View v = { .go = go, .z = exp(mix(log(z0), log(RM / 33.5 * R.s), go)), .roll = mix(h->rot + turn, h->rot, go), .tx = mix(256, h->hero[0], aim), .ty = mix(256, h->hero[1], aim),
               .cx = mix(R.w / 2.0, lx(LMX), go), .cy = mix(R.h * mid, ly(LMY), go) };
    v.c = cos(v.roll); v.q = sin(v.roll);
    return v;
}
static At view_at(const View *v, double x, double y) { double a = x - v->tx, b = y - v->ty; return (At){ v->cx + (a * v->c - b * v->q) * v->z, v->cy + (a * v->q + b * v->c) * v->z }; }
static void hero_cells(double a) {
    double k = RM / 33.5 * R.s;
    cell(X.hero, lx(LMX), ly(LMY), k, intro_header.rot, a * .75, a, a * .42);
    cell(X.hero_bud, lx(LBX), ly(LBY), k, intro_header.rot, a * .75, a, a * .42);
}
static bool chosen(int n) { return n == X.hero || n == X.hero_bud; }
/* a spot of the chosen cell, at p until the moment T, then on its way to its place in the logo */
static void own_spot(double u, double T, int i, At p, double on) {
    const Spot *o = &X.spot[i];
    double late = .06 * chance(i), m = smooth(part(u, T + late, T + .16 + late)), a = on * (1 - part(u, T + .12, T + .24));
    glow(mix(p.x, lx(o->to.x), m), mix(p.y, ly(o->to.y), m), 11 * R.dpr, o->channel, a * .95);
}
static void shine(double x, double y, double r, Rgb c, double a) {                    /* a glow of any colour */
    if (a <= .004 || r <= 0) return;
    Op o = op_round(OP_SHINE, x, y, r, MIN(a, 1), c);
    int z = 0;
    while (z < SIZES - 1 && SIZE_PX[z] * 1.18f < (float)r) z++;
    o.n = z;
    op_add(o);
}
static void neon(int first, double w, Rgb c, double a) {   /* the pieces since first, as a line of light, w pixels wide */
    static const double K[3] = { 9, 4, 1 }, A[3] = { .10, .2, .95 };
    if (a <= 0) return;
    Op o = lines_from(first, c, true);
    for (int k = 0; k < 3; k++) { o.half[k] = (float)(w * K[k] / 2); o.alpha[k] = (float)MIN(1, A[k] * a); }
    lines_add(o);
}
static void plain(int first, double w, Rgb c, double a) {
    if (a <= 0 || w <= 0) return;
    Op o = lines_from(first, c, true);
    o.half[0] = (float)(w / 2); o.alpha[0] = (float)MIN(1, a);
    lines_add(o);
}
static void circle(double x, double y, double r, double w, Rgb c, double a) {         /* a ring of light */
    if (a <= 0 || r <= 0 || w <= 0) return;
    Op o = op_round(OP_RING, x, y, r + w, 1, c);
    o.r = 0; o.clip_r = (float)r; o.half[0] = (float)(w / 2); o.alpha[0] = (float)(MIN(1, a) * MIN(1, w)); o.add = true;
    op_add(o);
}
static void area(int first, Rgb c, double a, bool add, double fade_y) {               /* what the pieces enclose; fade_y > 0: fainter from the top down to there */
    if (a <= 0) return;
    Op o = lines_from(first, c, add);
    o.kind = OP_AREA; o.a = (float)MIN(1, a); o.p = (float)fade_y;
    lines_add(o);
}
static void disc(double x, double y, double r, Rgb c, double a) { if (a > 0 && r > 0) op_add(op_round(OP_DISC, x, y, r, MIN(1, a), c)); }

/* letters and digits made of lines, 1 high */
static double text_x, text_y, text_h;
static void ink(double x, double y) { pen(text_x + x * text_h, text_y + (y - .5) * text_h); }
static void lift(void) { pen_down = false; }
static void oval(double x, double y, double rx, double ry, double a, double b) { for (int i = 0; i <= 24; i++) { double e = PI * mix(a, b, i / 24.0); ink(x + rx * cos(e), y + ry * sin(e)); } }
static double letter_width(char c) { return c == 'G' || c == 'M' ? .76 : c == '1' ? .5 : .6; }
static void letters(const char *text, double x, double y, double h, Rgb colour, double a) {
    if (a <= 0) return;
    double w = -.28;
    for (const char *c = text; *c; c++) w += letter_width(*c) + .28;
    int first = R.seg.n;
    text_x = x - w * h / 2; text_y = y; text_h = h;
    for (const char *c = text; *c; c++) {
        lift();
        switch (*c) {
        case '0': oval(.3, .5, .3, .5, 0, 2); break;
        case '1': ink(.1, .2); ink(.34, 0); ink(.34, 1); break;
        case '2': oval(.3, .29, .28, .29, -1, .2); ink(.02, 1); ink(.6, 1); break;
        case '3': oval(.28, .26, .27, .26, -.85, .5); lift(); oval(.28, .75, .31, .25, -.5, .85); break;
        case '4': ink(.46, 1); ink(.46, 0); ink(0, .7); ink(.62, .7); break;
        case '5': ink(.54, 0); ink(.1, 0); ink(.06, .46); oval(.28, .68, .31, .32, -.72, .8); break;
        case '6': oval(.3, .69, .3, .31, 0, 2); lift(); ink(.01, .64); ink(.1, .3); ink(.42, 0); break;
        case '7': ink(0, 0); ink(.6, 0); ink(.2, 1); break;
        case '8': oval(.3, .24, .25, .24, 0, 2); lift(); oval(.3, .74, .3, .26, 0, 2); break;
        case '9': oval(.3, .31, .3, .31, 0, 2); lift(); ink(.59, .36); ink(.5, .7); ink(.18, 1); break;
        case 'G': oval(.36, .5, .36, .5, -.25, -1.95); ink(.72, .52); ink(.42, .52); break;
        case 'S': oval(.31, .26, .28, .26, -.12, -1.5); oval(.31, .76, .30, .24, -.5, .85); break;
        case 'M': ink(0, 1); ink(0, 0); ink(.38, .62); ink(.76, 0); ink(.76, 1); break;
        }
        text_x += (letter_width(*c) + .28) * h;
    }
    neon(first, h * .085, colour, a);
}

/* made once: outlines, pairs, the tree of spots, the land */
enum { RIM = 72, LAND = 128, LEVELS = 11 };
typedef struct { double x, y; int n, up; } Knot;           /* a group of spots; up: the group it came from, one level higher */
static struct {
    bool ready;
    float rim[64][RIM];                                    /* how far each cell reaches, in 72 directions */
    bool odd[64];                                          /* cut-off pieces at the edge of the image */
    int pair[64][2], pairs;                                /* mother, bud */
    Knot *level[LEVELS]; int knots[LEVELS];
    float *land;
    float way[5][24][2]; int ways[5];                      /* the hunt: where each eater goes */
    float *eaten; u8 *eater;                               /* when each spot is eaten, and by whom */
} M;
static void split(int *list, int n, int level, int up) {
    double x = 0, y = 0, lo[2] = { 1e9, 1e9 }, hi[2] = { -1e9, -1e9 };
    for (int i = 0; i < n; i++) {
        const Spot *p = &X.spot[list[i]];
        x += p->x; y += p->y;
        lo[0] = MIN(lo[0], p->x); hi[0] = MAX(hi[0], p->x); lo[1] = MIN(lo[1], p->y); hi[1] = MAX(hi[1], p->y);
    }
    int me = M.knots[level]++;
    M.level[level][me] = (Knot){ x / n, y / n, n, up };
    if (level == LEVELS - 1) return;
    if (n == 1) { split(list, 1, level + 1, me); return; }
    bool across = hi[0] - lo[0] > hi[1] - lo[1];
    for (int i = 1; i < n; i++) {                          /* sorted along the longer side */
        int k = list[i], j = i, v = across ? X.spot[k].x : X.spot[k].y;
        while (j > 0 && (across ? X.spot[list[j - 1]].x : X.spot[list[j - 1]].y) > v) { list[j] = list[j - 1]; j--; }
        list[j] = k;
    }
    split(list, n / 2, level + 1, me);
    split(list + n / 2, n - n / 2, level + 1, me);
}
static At on_way(int k, double v) {                        /* a smooth curve through the points of the way */
    int n = M.ways[k] - 3;
    double f = CLAMP(v, 0, .9999) * n, a, r[2];
    int i = (int)f;
    a = f - i;
    for (int d = 0; d < 2; d++) {
        double p0 = M.way[k][i][d], p1 = M.way[k][i + 1][d], p2 = M.way[k][i + 2][d], p3 = M.way[k][i + 3][d];
        r[d] = .5 * (2 * p1 + (p2 - p0) * a + (2 * p0 - 5 * p1 + 4 * p2 - p3) * a * a + (3 * p1 - p0 - 3 * p2 + p3) * a * a * a);
    }
    return (At){ r[0], r[1] };
}
static double reach_at(int n, double dy, double dx) { return M.rim[n][((int)floor(atan2(dy, dx) / TAU * RIM + .5) + RIM) % RIM]; }
static void make_more(void) {
    if (M.ready) return;
    if (!colony_plan.n) plan_colony();
    const IntroHeader *h = &intro_header;
    for (int n = 0; n < h->cells; n++) {
        const float *pic = X.picture[0] + (size_t)n * CELL_P * CELL_P * PLANES;
        float far[RIM], calm[RIM], most = 0, sum = 0;
        for (int i = 0; i < RIM; i++) {
            double a = i * TAU / RIM, c = cos(a), s = sin(a);
            far[i] = 6;
            for (double d = 6; d < CELL_P / 2 - 1; d += .5) {
                const float *q = pic + ((int)(CELL_P / 2 + d * s) * CELL_P + (int)(CELL_P / 2 + d * c)) * PLANES;
                float g = q[3], light = MIN(1, q[0] + .42f * g * g + .62f * q[4]) + MIN(1, q[1] + .62f * g * sqrtf(g) + .82f * q[4]) + MIN(1, q[2] + g + q[4]);
                if (light * 255 > 36) far[i] = (float)d;
            }
        }
        for (int i = 0; i < RIM; i++) {                    /* the middle one of seven, then a little smoother */
            float v[7];
            for (int j = 0; j < 7; j++) { float f = far[(i + j + RIM - 3) % RIM]; int k = j; while (k > 0 && v[k - 1] > f) { v[k] = v[k - 1]; k--; } v[k] = f; }
            calm[i] = v[3];
        }
        for (int i = 0; i < RIM; i++) { float r = M.rim[n][i] = (calm[(i + RIM - 1) % RIM] + 2 * calm[i] + calm[(i + 1) % RIM]) / 4; most = MAX(most, r); sum += r; }
        M.odd[n] = sum / RIM < .62f * most;
        bool all = chosen(n);
        for (int i = 0; i < X.wholes; i++) all = all || X.whole[i] == n;
        if (!all) M.odd[n] = true;
    }
    for (int i = 0; i < h->cells; i++) {
        if (X.cell[i].nucleus || M.odd[i]) continue;
        int best = -1; double d = 62;
        for (int j = 0; j < h->cells; j++) { double q = hypot(X.cell[i].x - X.cell[j].x, X.cell[i].y - X.cell[j].y); if (X.cell[j].nucleus && q < d) { d = q; best = j; } }
        if (best >= 0) { M.pair[M.pairs][0] = i == X.hero_bud ? X.hero : best; M.pair[M.pairs++][1] = i; }
    }
    for (int i = 0; i < h->spots; i++) {
        X.spot[i].lost = !X.spot[i].own;
        for (int n = 0; n < h->cells && X.spot[i].lost; n++) X.spot[i].lost = M.odd[n] || hypot(X.spot[i].x - X.cell[n].x, X.spot[i].y - X.cell[n].y) > 1.12 * reach_at(n, X.spot[i].y - X.cell[n].y, X.spot[i].x - X.cell[n].x);
    }
    int *list = NEW(int, h->spots);
    for (int i = 0; i < h->spots; i++) list[i] = i;
    for (int i = 0; i < LEVELS; i++) M.level[i] = NEW(Knot, MIN(1 << i, h->spots));
    split(list, h->spots, 0, 0);
    mem_free(list);
    M.land = NEW(float, LAND * LAND);
    for (int n = 0; n < h->cells; n++) {
        const Cell *e = &X.cell[n];
        for (int y = 0; y < LAND; y++) for (int x = 0; x < LAND; x++) {
            double dx = x * 4 - e->x, dy = y * 4 - e->y, d = hypot(dx, dy);
            if (d > 60) continue;
            double q = d / M.rim[n][((int)floor(atan2(dy, dx) / TAU * RIM + .5) + RIM) % RIM], nx = dx - e->nx, ny = dy - e->ny;
            float *to = &M.land[y * LAND + x];
            if (q < 1) *to = MAX(*to, (float)(13 * sqrt(1 - q * q)));
            if (e->nucleus) *to += (float)(34 * exp(-(nx * nx + ny * ny) / 70));
        }
    }
    for (int i = 0; i < h->spots; i++) {
        int a = (X.spot[i].x + 2) / 4, b = (X.spot[i].y + 2) / 4;
        for (int y = b - 1; y <= b + 1; y++) for (int x = a - 1; x <= a + 1; x++) if (x >= 0 && x < LAND && y >= 0 && y < LAND) { float *to = &M.land[y * LAND + x]; *to = MIN(70, *to + (x == a && y == b ? 9 : 3)); }
    }
    for (int pass = 0; pass < 6; pass++) {                 /* smooth hills */
        int step = pass % 2 ? LAND : 1;
        for (int j = 0; j < LAND; j++) {
            float was = 0;
            for (int i = 0; i < LAND; i++) { float *p = &M.land[pass % 2 ? i * LAND + j : j * LAND + i], v = *p, next = i + 1 < LAND ? p[step] : 0; *p = (was + 2 * v + next) / 4; was = v; }
        }
    }
    for (int y = 0; y < LAND; y++) for (int x = 0; x < LAND; x++) { double e = MIN(MIN(x, y), LAND - 1 - MAX(x, y)); M.land[y * LAND + x] *= (float)(1.35 * smooth(part(e, 0, 14))); }
    /* five columns of cells, one for each eater; down and up in turn */
    int free_[64], n = 0;
    for (int i = 0; i < h->cells; i++) {
        if (chosen(i) || M.odd[i]) continue;
        int j = n++;
        while (j > 0 && X.cell[free_[j - 1]].x > X.cell[i].x) { free_[j] = free_[j - 1]; j--; }
        free_[j] = i;
    }
    for (int k = 0; k < 5; k++) {
        int from = (int)(k * n / 5.0 + .5), to = (int)((k + 1) * n / 5.0 + .5), m = 0, sign = k % 2 ? -1 : 1;
        if (to - from > 18) to = from + 18;
        for (int i = from + 1; i < to; i++) { int c = free_[i], j = i; while (j > from && sign * X.cell[free_[j - 1]].y > sign * X.cell[c].y) { free_[j] = free_[j - 1]; j--; } free_[j] = c; }
        if (from >= to) continue;
        const Cell *a = &X.cell[free_[from]], *z = &X.cell[free_[to - 1]];
        for (int i = 0; i < 2; i++, m++) { M.way[k][m][0] = (float)a->x; M.way[k][m][1] = k % 2 ? 552 : -40; }
        for (int i = from; i < to; i++, m++) { M.way[k][m][0] = (float)(X.cell[free_[i]].x + ((i - from) % 2 ? 9 : -9)); M.way[k][m][1] = (float)X.cell[free_[i]].y; }
        for (int i = 0; i < 2; i++, m++) { M.way[k][m][0] = (float)(z->x + 20); M.way[k][m][1] = (float)(z->y + (k % 2 ? -34 : 34)); }
        M.ways[k] = m;
    }
    M.eaten = NEW(float, h->spots); M.eater = NEW(u8, h->spots);
    for (int i = 0; i < h->spots; i++) M.eaten[i] = 9;
    for (int j = 0; j <= 200; j++) for (int k = 0; k < 5; k++) {
        if (M.ways[k] < 4) continue;
        At e = on_way(k, j / 200.0);
        for (int i = 0; i < h->spots; i++) if (!X.spot[i].own && M.eaten[i] > 8 && hypot(e.x - X.spot[i].x, e.y - X.spot[i].y) < 27) { M.eaten[i] = (float)(.02 + .68 * j / 200); M.eater[i] = (u8)k; }
    }
    M.ready = true;
}
static int some_cell(double i) { return colony_plan.goods ? colony_plan.good[(int)(chance(i) * colony_plan.goods)] : 0; }
static double reach_of(int n, double least) { return MAX(least, colony_plan.reach[n]); }

/* 8. what buddy does first: the outline of every cell */
static Rgb cell_colour(int n) {
    static const u32 SET[8] = { 0x4db4ff, 0xff5fc8, 0x3ce6b4, 0xffc24a, 0x8f7dff, 0x5ce1ff, 0xff8a70, 0xb4e650 };
    return n == X.hero ? hex(0xff5fc8) : n == X.hero_bud ? hex(0x5ce1ff) : hex(SET[(n * 3 + n / 8) % 8]);
}
static void outline(int n, At p, const View *v, double part_) {
    At was = { 0, 0 };
    for (int i = 0; i <= RIM * part_; i++) {
        double b = i * TAU / RIM + v->roll, r = M.rim[n][i % RIM] * v->z;
        At e = { p.x + r * cos(b), p.y + r * sin(b) };
        if (i) seg(was.x, was.y, e.x, e.y, 1, 0);
        was = e;
    }
}
static void segmentation(double u, double t) {
    const IntroHeader *h = &intro_header;
    View v = close_up(u, .62, 1.02, MIN(R.w, R.h) * .98 / 512, -.35, .48);
    double out = 1 - smooth(part(u, 1.04, 1.22)), others = 1 - smooth(part(u, .84, 1.0));
    for (int n = 0; n < h->cells; n++) {
        double a = (chosen(n) ? out : others) * part(u, 0, .1), t0 = .03 + .22 * chance(n + 4), q = smooth(part(u, t0, t0 + .34)), pop = part(u, t0 + .30, t0 + .42), lit = pop * (1 - part(u, t0 + .42, t0 + .7));
        if (M.odd[n] || a <= 0) continue;
        At p = view_at(&v, X.cell[n].x, X.cell[n].y);
        cell(n, p.x, p.y, v.z, v.roll, a * (.25 + .5 * part(u, .5, .85)), a * (.35 + .65 * part(u, .4, .8)), a * .5);
        if (pop > 0) { int first = R.seg.n; outline(n, p, &v, 1); area(first, cell_colour(n), a * (.15 * pop + .26 * lit) * (1 - .8 * part(u, .72, .95)), true, 0); }
        if (q > 0) { int first = R.seg.n; outline(n, p, &v, q); neon(first, 1.7 * R.dpr * mix(1, 1.4, v.go), pop > 0 ? cell_colour(n) : hex(0xbfe6ff), a * (chosen(n) ? 1 - part(u, 1.0, 1.12) : 1)); }
        if (q > 0 && q < 1) { int i = (int)(RIM * q) % RIM; double b = i * TAU / RIM + v.roll, r = M.rim[n][i] * v.z; shine(p.x + r * cos(b), p.y + r * sin(b), 17 * R.dpr, hex(0x96d2ff), a); }
    }
    for (int i = 0; i < M.pairs; i++) {                    /* mother and bud belong together */
        int m = M.pair[i][0], b = M.pair[i][1], first = R.seg.n;
        double q = smooth(part(u, .54 + .02 * i, .68 + .02 * i)), a = b == X.hero_bud ? 1 - part(u, .95, 1.05) : others;
        if (q <= 0 || a <= 0) continue;
        At p = view_at(&v, X.cell[m].x, X.cell[m].y), e = view_at(&v, X.cell[b].x, X.cell[b].y);
        e.x = mix(p.x, e.x, q); e.y = mix(p.y, e.y, q);
        seg(p.x, p.y, e.x, e.y, 1, 0);
        neon(first, 2.4 * R.dpr, hex(0xffffff), a);
        shine(p.x, p.y, 16 * R.dpr, hex(0xc8e1ff), a); shine(e.x, e.y, 16 * R.dpr, hex(0xc8e1ff), a);
    }
    for (int i = 0; i < h->spots; i++) if (X.spot[i].own) own_spot(u, 1.02, i, view_at(&v, X.spot[i].x, X.spot[i].y), part(u, .74, .9));
    finish(u, 1.02, t);
}

/* 9. one blob is many mRNAs: it falls apart, and they are counted */
static void count(double u, double t) {
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, size = MIN(W, H), out = 1 - smooth(part(u, 1.04, 1.22)), others = 1 - smooth(part(u, .86, 1.0)), step = 10 * pow(part(u, .03, .60), .9), show = part(u, .50, .72), born = part(u, 0, .08);
    View v = close_up(u, .64, 1.02, size * .70 / 512, -.35, .41);
    int l = MIN(9, (int)step), total = h->spots, now_ = total;
    double f = smooth(clamp01(step - l)), pop = 0;
    if (show > 0) for (int n = 0; n < h->cells; n++) {
        double a = (chosen(n) ? out : others) * show;
        At p = view_at(&v, X.cell[n].x, X.cell[n].y);
        cell(n, p.x, p.y, v.z, v.roll, a * .75 * part(u, .7, .9), a, a * .42);
    }
    if (step < 10) {
        double tight = mix(.35, 1, pow(clamp01(step / 9), 1.2)), loose = 1 - pow(clamp01(step / 9), 1.2), lv = l + f, r = MAX(9 * R.dpr, size * .52 * pow(.66, lv)) * (1 + .05 * sin(u * 14));
        for (int i = 0; i < M.knots[l + 1]; i++) {
            const Knot *d = &M.level[l + 1][i], *m = &M.level[l][d->up];
            At a = view_at(&v, m->x, m->y), b = view_at(&v, d->x, d->y);
            glow(mix(W / 2, mix(a.x, b.x, f), tight) + sin(u * 24 + d->x) * size * .004 * loose, mix(H * .41, mix(a.y, b.y, f), tight), r, GOLD, born * mix(.62, 1, MIN(1, lv / 5)));
        }
        now_ = CLAMP((int)(pow(total, step / 10) + .5), 1, total);
    } else {
        pop = 1 - part(u, .60, .76);
        for (int i = 0; i < total; i++) {
            const Spot *p = &X.spot[i];
            At e = view_at(&v, p->x, p->y);
            if (p->own && u > .98) own_spot(u, 1.0, i, e, 1);
            else glow(e.x, e.y, CLAMP(v.z * 3.4, 6.5 * R.dpr, 11 * R.dpr) * (1 + .6 * pop), p->channel, (p->own ? 1 : others) * .95);
        }
    }
    char text[16];
    snprintf(text, sizeof text, "%d", now_);
    letters(text, W / 2, H * .915, MIN(W * .12, H * .08) * (1 + .18 * pop), hex(0xffd76a), born * (1 - part(u, .66, .76)));
    finish(u, 1.02, t);
}

/* 10. the image as a landscape: every cell a hill, every nucleus a mountain, every spot a peak */
static double height_at(double x, double y) {
    double a = CLAMP(x / 4, 0, LAND - 1.01), b = CLAMP(y / 4, 0, LAND - 1.01);
    int i = (int)a, j = (int)b;
    const float *p = &M.land[j * LAND + i];
    return mix(mix(p[0], p[1], a - i), mix(p[LAND], p[LAND + 1], a - i), b - j);
}
static Seen above(const Camera *m, double x, double y, double z) {
    double a = x - m->tx, b = y - m->ty, u = a * m->c - b * m->q, v = a * m->q + b * m->c, d = MAX(20, m->D - v * m->st - z * m->ct);
    return (Seen){ m->cx + m->f * u / d, m->cy + m->f * (v * m->ct - z * m->st) / d, m->f / d, 1 };
}
static void landscape(double u, double t) {
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, k = smooth(part(u, .60, 1.0)), tilt = mix(1.17, 0, smooth(part(u, .55, .92))), roll = mix(h->rot - .8 + .25 * u, h->rot, smooth(part(u, .45, 1.0))), high = 1 - smooth(part(u, .66, .94));
    double fly = 80 * (1 - slow_end(part(u, 0, .75))), aim = smooth(part(u, .5, .94));
    Camera m = { .f = 1.15 * MIN(W, H * 1.25), .c = cos(roll), .q = sin(roll), .ct = cos(tilt), .st = sin(tilt), .cx = mix(W / 2, lx(LMX), k), .cy = mix(H / 2, ly(LMY), k) };
    m.D = exp(mix(log(m.f / (MIN(W, H * 1.4) / 300)), log(m.f / (RM / 33.5 * R.s)), k));
    m.tx = mix(262, h->hero[0], aim) - m.q * fly; m.ty = mix(262, h->hero[1], aim) + m.c * fly;
    double rise = bounce(part(u, .04, .42)) * high * 1.35, flat = 1 - smooth(part(u, .78, .96)), out = 1 - smooth(part(u, 1.04, 1.22)), show = smooth(part(u, .62, .86)), others = 1 - smooth(part(u, .84, 1.0));
    enum { ROWS = 60, ACROSS = 200 };
    static const u32 TOP[3] = { 0x3f8cff, 0x8c7bff, 0xff7ad2 };
    const double FAR = 330;
    if (flat > 0) for (int j = 0; j < ROWS; j++) {         /* lines over the land, from the back to the front; each hides what lies behind it */
        double v = mix(-FAR, FAR, (double)j / (ROWS - 1));
        Seen p[ACROSS + 1]; double tall[ACROSS + 1];
        int n = 0;
        for (int i = 0; i <= ACROSS; i++) {
            double a = mix(-FAR, FAR, (double)i / ACROSS), x = 256 + a * m.c + v * m.q, y = 256 - a * m.q + v * m.c;
            if (x > 0 && y > 0 && x < 512 && y < 512) { tall[n] = height_at(x, y); p[n] = above(&m, x, y, tall[n] * rise); n++; }
        }
        if (n < 2) continue;
        double drop = 40 * p[0].z * m.st + 2, near = CLAMP((p[n / 2].z * m.D / m.f - .55) / .8, 0, 1), late = .12 * (1 - (double)j / ROWS), on = part(u, late, .08 + late);
        int first = R.seg.n;
        for (int i = 0; i + 1 < n; i++) seg(p[i].x, p[i].y, p[i + 1].x, p[i + 1].y, 1, 0);
        seg(p[n - 1].x, p[n - 1].y, p[n - 1].x, p[n - 1].y + drop, 1, 0); seg(p[n - 1].x, p[n - 1].y + drop, p[0].x, p[0].y + drop, 1, 0); seg(p[0].x, p[0].y + drop, p[0].x, p[0].y, 1, 0);
        area(first, (Rgb){ 3 / 255.0f, 4 / 255.0f, 8 / 255.0f }, flat, false, 0);
        for (int c = 0; c < 3; c++) {                      /* by height: blue, violet, pink */
            first = R.seg.n;
            for (int i = 0; i + 1 < n; i++) { double z = (tall[i] + tall[i + 1]) / 2; if ((z > 13) + (z > 29) == c) seg(p[i].x, p[i].y, p[i + 1].x, p[i + 1].y, 1, 0); }
            if (R.seg.n > first) neon(first, 1.25 * R.dpr * mix(.8, 1.3, near), hex(TOP[c]), flat * on * mix(.45, 1, near));
        }
        double v0 = v - FAR / ROWS, v1 = v + FAR / ROWS;   /* the peaks on this strip */
        for (int i = 0; i < h->spots; i++) {
            const Spot *s = &X.spot[i];
            double w = (s->x - 256) * m.q + (s->y - 256) * m.c;
            if (w < v0 || w >= v1 || X.spot[i].lost) continue;
            Seen e = above(&m, s->x, s->y, height_at(s->x, s->y) * rise + 1);
            glow(e.x, e.y, CLAMP(e.z * 3, 3.6 * R.dpr, 16 * R.dpr), s->channel, (s->own ? flat : MIN(flat, others)) * part(u, .16, .32) * .95);
        }
        for (int i = 0; i < h->cells; i++) {
            double x = X.cell[i].x + X.cell[i].nx, y = X.cell[i].y + X.cell[i].ny, w = (x - 256) * m.q + (y - 256) * m.c;
            if (!X.cell[i].nucleus || w < v0 || w >= v1) continue;
            Seen e = above(&m, x, y, height_at(x, y) * rise);
            glow(e.x, e.y, e.z * 26, BLUE, flat * part(u, .1, .3) * .7);
        }
    }
    if (show > 0) for (int n = 0; n < h->cells; n++) {
        double a = (chosen(n) ? out : others) * show;
        Seen p = above(&m, X.cell[n].x, X.cell[n].y, 0);
        cell(n, p.x, p.y, p.z, roll, a * .75, a, a * .42);
    }
    for (int i = 0; i < h->spots; i++) if (X.spot[i].own) { Seen e = above(&m, X.spot[i].x, X.spot[i].y, 0); own_spot(u, 1.02, i, (At){ e.x, e.y }, part(u, .8, .94)); }
    finish(u, 1.02, t);
}

/* 11. a gene switches on, and its mRNAs pour out of the nucleus */
static At burst_path(At from, At to, double v, double swing) {
    double w = sin(PI * v) * swing, d = atan2(to.y - from.y, to.x - from.x);
    return (At){ mix(from.x, to.x, v) - sin(d) * w, mix(from.y, to.y, v) + cos(d) * w };
}
static void burst(double u, double t) {
    static const double BEAT[3] = { .10, .29, .48 }, GENE[2][2] = { { -62, -34 }, { 58, 46 } };
    const IntroHeader *h = &intro_header;
    double s0 = R.s, ox0 = R.ox, oy0 = R.oy, view = smooth(part(u, .12, .92)), hx = mix(R.w / 2.0, lx(LMX), view), hy = mix(R.h * .48, ly(LMY), view), s = R.s = s0 * exp(mix(log(2.6), 0, view));
    R.ox = hx - LMX * s; R.oy = hy - LMY * s;
    double kk = RM / 33.5 * s, on = part(u, 0, .1) * (1 - smooth(part(u, 1.04, 1.22))), back = -.5 * (1 - view), dna = on * (1 - part(u, .55, .85));
    At gene[2];
    for (int i = 0; i < 2; i++) gene[i] = (At){ lx(LMX + GENE[i][0] * cos(back) - GENE[i][1] * sin(back)), ly(LMY + GENE[i][0] * sin(back) + GENE[i][1] * cos(back)) };
    cell(X.hero, hx, hy, kk, h->rot, on * .75 * part(u, .3, .8), 0, on * .42);
    cell(X.hero_bud, lx(LBX), ly(LBY), kk, h->rot, on * .75 * part(u, .4, .85), 0, on * .42);
    glow(hx, hy, kk * 21, BLUE, on * mix(.42, .8, view));
    nucleus(hx, hy, kk * mix(1.35, 1, view), on * mix(.38, 1, view), h->rot + back);
    if (dna > 0) for (int j = 0; j < 7; j++) {             /* threads of DNA */
        int first = R.seg.n;
        At was = { 0, 0 };
        for (int i = 0; i <= 140; i++) {
            double a = i / 140.0 * TAU + j * .9 + u * .7, r = 178 * (.62 + .24 * sin(a * 3 + j * 2.1) + .13 * sin(a * 5 + j)), b = a * 2 + j * 1.7;
            At p = { lx(LMX + r * cos(b)), ly(LMY + r * .92 * sin(b + .07 * j)) };
            if (i) seg(was.x, was.y, p.x, p.y, 1, 0);
            was = p;
        }
        neon(first, 1.5 * R.dpr, hex(0x7fb4ff), dna * .42);
    }
    for (int i = 0; i < 3; i++) {
        At p = gene[i % 2];
        double b = BEAT[i], f = part(u, b, b + .025) * (1 - part(u, b + .025, b + .2)), e = part(u, b, b + .3);
        if (e <= 0) continue;
        glow(p.x, p.y, 110 * s * (.5 + f), GOLD, f * on);
        shine(p.x, p.y, 240 * s * (.4 + e), hex(0xff823c), f * .8 * on);
        for (int k = 0; k < 5; k++) circle(p.x, p.y, 250 * s * slow_end(e), (6 + 13 * k) * s, hex(0xffb45a), .055 * (1 - e) * (1 - e) * on);
    }
    for (int i = 0; i < 2; i++) glow(gene[i].x, gene[i].y, 46 * s, GOLD, on * part(u, .08, .12) * (1 - part(u, .8, 1)));
    for (int i = 0; i < h->spots; i++) {
        const Spot *p = &X.spot[i];
        double t0 = BEAT[i % 3] + .05 * chance(i + 2), e = part(u, t0, t0 + .42 + .12 * chance(i + 5)), swing = 190 * s * (chance(i + 8) - .5) * 2, late = .06 * chance(i), m = smooth(part(u, 1.02 + late, 1.18 + late)), a = 1 - part(u, 1.14, 1.26);
        if (!p->own || e <= 0) continue;
        Pt end = in_hero(p, kk);
        At to = { end.x, end.y }, now_ = burst_path(gene[i % 3 % 2], to, slow_end(e), swing);
        for (int j = 1; j < 24 && e < 1; j++) { At o = burst_path(gene[i % 3 % 2], to, slow_end(clamp01(e - j * .0075)), swing); glow(o.x, o.y, mix(17, 9, view) * R.dpr * (1 - j / 28.0), p->channel, .30 * (1 - j / 24.0) * a); }
        glow(mix(now_.x, lx(p->to.x), m), mix(now_.y, ly(p->to.y), m), mix(21, 11, view) * R.dpr * (1 + .5 * (1 - e)), p->channel, a);
    }
    R.s = s0; R.ox = ox0; R.oy = oy0;
    finish(u, 1.02, t);
}

/* 12. the cell cycle as a clock */
static void cycle(double u, double t) {
    enum { HOURS = 12 };
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, on = part(u, 0, .1), out = 1 - smooth(part(u, 1.05, 1.24)), hand = part(u, .04, .70), turn = hand * HOURS, go = smooth(part(u, .69, 1.0)), left = 1 - smooth(part(u, .72, .88));
    double cx = mix(W / 2, lx(LMX), go), cy = mix(H / 2, ly(LMY), go), r = MIN(W, H) * .365, kk = RM / 33.5 * R.s, k0 = r * .205 / 28, ring = on * left, angle = hand * TAU - PI / 2, lit_hand = ring * part(hand, 0, .02);
    circle(cx, cy, r * .70, 9 * R.dpr, NEON, .10 * ring); circle(cx, cy, r * .70, 1.6 * R.dpr, NEON, .6 * ring);
    int first = R.seg.n;
    for (int i = 0; i < 60; i++) { double a = i * TAU / 60, r1 = r * .70, r2 = r1 - r * (i % 5 ? .025 : .055); seg(cx + r1 * cos(a), cy + r1 * sin(a), cx + r2 * cos(a), cy + r2 * sin(a), 1, 0); }
    plain(first, 1.6 * R.dpr, NEON, .6 * ring);
    for (int j = 0; j < 46; j++) {                         /* the light behind the hand */
        double a = angle - j * .020 * MIN(1, hand * 6);
        first = R.seg.n;
        seg(cx + r * .06 * cos(a), cy + r * .06 * sin(a), cx + r * .69 * cos(a), cy + r * .69 * sin(a), 1, 0);
        plain(first, r * .035, hex(0x4688ff), lit_hand * .13 * (1 - j / 46.0));
    }
    first = R.seg.n;
    seg(cx, cy, cx + r * .69 * cos(angle), cy + r * .69 * sin(angle), 1, 0);
    neon(first, 2.2 * R.dpr, hex(0xdbe9ff), lit_hand);
    shine(cx, cy, r * .09, hex(0xd2e6ff), ring);
    static const struct { const char *name; double hour; u32 colour; double from; } PHASE[4] = { { "G1", 1.9, 0x3cff78, 0 }, { "S", 5, 0xffc428, 4 }, { "G2", 7.4, 0xff46eb, 6 }, { "M", 10.2, 0x7fb4ff, 9 } };
    for (int i = 0; i < 4; i++) {
        double a = PHASE[i].hour / HOURS * TAU - PI / 2, f = PHASE[i].from;
        letters(PHASE[i].name, cx + r * .46 * cos(a), cy + r * .46 * sin(a), r * .115, hex(PHASE[i].colour), ring * part(turn, f, f + .7) * (.55 + .45 * (1 - part(turn, f + 3, f + 4))));
    }
    for (int i = 0; i < HOURS; i++) {
        bool last = i == HOURS - 1;
        double a = (i + .5) / HOURS * TAU - PI / 2, lit = part(turn, i + .1, i + 1.3), flash = lit * (1 - part(turn, i + .9, i + 3)), vis = on * (last ? out : left);
        if (vis <= 0) continue;
        int n = last || !colony_plan.goods ? X.hero : colony_plan.good[(i * 5 + 2) % colony_plan.goods];
        double k = last ? exp(mix(log(k0 * 28 / 31), log(kk), go)) : k0 * 28 / reach_of(n, 16), x = cx + r * cos(a), y = cy + r * sin(a), un = last ? k * 33.5 / RM : k0 * 28 / RM;
        if (last) { x = mix(x, lx(LMX), go); y = mix(y, ly(LMY), go); }
        double dir = last ? 0 : chance(i + 3) * 1.2 - .6, bud = i < 3 ? 0 : mix(.25, last ? 1 : .92, (i - 3.0) / (HOURS - 4)) * bounce(lit), dx = LBX - LMX, dy = LBY - LMY, d = bud > 0 ? mix(last ? .62 : .60, last ? 1 : .90, bud) : 0;
        double bx = x + (dx * cos(dir) - dy * sin(dir)) * un * d, by = y + (dx * sin(dir) + dy * cos(dir)) * un * d, dim = .3 + .7 * lit;
        bool divides = i >= 9 && !last;
        if (flash > 0) glow(x, y, k0 * 70, BLUE, flash * vis * .8);
        if (bud > 0) cell(X.hero_bud, bx, by, un * RM / 33.5 * bud, h->rot + dir, vis * .75 * lit, 0, vis * .5);
        cell(n, x, y, k, h->rot + dir, vis * .75 * lit, vis * dim * (divides ? .6 : 1), vis * .5 * dim);
        if (divides && lit > 0) nucleus(mix(x, bx, lit), mix(y, by, lit), un * RM / 33.5 * .8, vis * lit, dir);
    }
    for (int i = 0; i < h->spots; i++) if (X.spot[i].own) { Pt p = in_hero(&X.spot[i], kk); own_spot(u, 1.02, i, (At){ p.x, p.y }, part(u, .9, 1.0)); }
    finish(u, 1.02, t);
}

/* 13. a plate with colonies, then one colony, then one cell. Distances in the logo's units; 0,0 is the chosen cell */
static void petri(double u, double t) {
    const IntroHeader *h = &intro_header;
    const double PLATE = 88000, PX = -27000, PY = 20000;
    double W = R.w, H = R.h, dpr = R.dpr, v0 = .43 * MIN(W, H) / PLATE, z = exp(mix(log(v0), log(R.s), smooth(part(u, .14, 1.0)))), out = 1 - smooth(part(u, 1.04, 1.22)), on = part(u, 0, .1), aim = smooth(part(u, .14, .62));
    double cx = mix(W / 2 - PX * v0, lx(LMX), aim), cy = mix(H / 2 - PY * v0, ly(LMY), aim), plate = on * (1 - part(z * 16500, .30 * MIN(W, H), 1.1 * MAX(W, H))), px = cx + PX * z, py = cy + PY * z, pr = PLATE * z;
    if (plate > 0) {
        disc(px, py, pr, hex(0x0d1c2e), plate); disc(px, py, pr * .94, hex(0x12263c), plate);
        for (int k = 0; k < 8; k++) disc(px - pr * .02 * k, py - pr * .025 * k, pr * (.86 - .1 * k), hex(0x2f6288), .055 * plate);
        circle(px, py, pr, 3 * dpr, hex(0x6fb0ff), .8 * plate); circle(px, py, pr * .94, 1.5 * dpr, hex(0x6fb0ff), .5 * plate); circle(px, py, pr, 14 * dpr, hex(0x6fb0ff), .10 * plate);
        static const double SHEEN[3][4] = { { -2.7, -2.0, .90, 5 }, { -1.9, -1.78, .90, 5 }, { .5, .95, .97, 3 } };
        for (int i = 0; i < 3; i++) {
            int first = R.seg.n;
            const double *e = SHEEN[i];
            for (int j = 0; j < 24; j++) { double a = mix(e[0], e[1], j / 24.0), b = mix(e[0], e[1], (j + 1) / 24.0), r = pr * e[2]; seg(px + r * cos(a), py + r * sin(a), px + r * cos(b), py + r * sin(b), 1, 0); }
            plain(first, e[3] * dpr * z / v0, hex(0xcfe6ff), .5 * plate);
        }
    }
    double cells = smooth(part(z * RM, 2.2 * dpr, 7 * dpr));
    for (int i = 0; i < 22; i++) {                         /* colonies: number 0 is ours */
        static const u32 CREAM[3] = { 0xd8d2bd, 0xe6dfc8, 0xc9c6b8 };
        double a = i * 2.39996, r = .86 * sqrt((i + .5) / 22) * PLATE, X0 = i ? PX + r * cos(a) : 0, Y0 = i ? PY + r * sin(a) : 0, t0 = .02 + .16 * chance(i + 3);
        if (i && hypot(X0, Y0) < 28500) continue;
        double size = bounce(part(u, t0, t0 + .36)) * (i ? mix(4200, 10500, chance(i + 9)) : 16200) * z, x = cx + X0 * z, y = cy + Y0 * z, al = on * (i ? 1 : 1 - part(z * RM, 3.5 * dpr, 10 * dpr)) * (1 - part(u, .8, .95));
        disc(x + size * .12, y + size * .16, size, hex(0x04070d), al * .35);
        disc(x, y, size, hex(CREAM[i % 3]), al);
        for (int k = 1; k < 6; k++) disc(x - size * .02 * k, y - size * .024 * k, size * (1 - .13 * k), hex(0xf7f3e4), al * .13);
        shine(x - size * .30, y - size * .34, size * .62, hex(0xfff6dc), al * .55);
    }
    if (cells > 0) {
        const double STEP = 1470;
        double others = cells * (1 - smooth(part(u, .84, .99))), kk = z * RM / 33.5;
        shine(cx, cy, 17000 * z, hex(0x6e788c), others * .5 * (1 - part(z * RM, 7 * dpr, 40 * dpr)));
        if (others > 0) for (int j = -13; j <= 13; j++) for (int i = -12; i <= 12; i++) {
            double x = (i + (j & 1) / 2.0) * STEP, y = j * STEP * .866, d = hypot(x, y);
            int n = i * 31 + j * 17 + 700;
            if (d < 10 || d > 15600 + 700 * chance(n) || hypot(x - LBX + LMX, y - LBY + LMY) < 900) continue;
            double a = cx + (x + 620 * (chance(n) - .5)) * z, b = cy + (y + 620 * (chance(n + 1) - .5)) * z;
            if (a < -60 * kk || b < -60 * kk || a > W + 60 * kk || b > H + 60 * kk) continue;
            int w = some_cell(n + 3);
            double k = kk * 28 / reach_of(w, 14);
            if (k * 30 < 6 * dpr) shine(a, b, kk * 58, hex(0xe6dcc0), others * .55);
            else cell(w, a, b, k, chance(n + 5) * 6, others * .7, others * .85, others * .4);
        }
        double a = cells * out;
        cell(X.hero, cx, cy, kk, h->rot, a * .75, a, a * .42);
        cell(X.hero_bud, cx + (LBX - LMX) * z, cy + (LBY - LMY) * z, kk, h->rot, a * .75, a, a * .42);
    }
    for (int i = 0; i < h->spots; i++) if (X.spot[i].own) { Pt p = in_hero(&X.spot[i], RM / 33.5 * R.s); own_spot(u, 1.02, i, (At){ cx + (p.x - lx(LMX)) * z / R.s, cy + (p.y - ly(LMY)) * z / R.s }, part(u, .86, .98)); }
    finish(u, 1.02, t);
}

/* 14. the eaters of the logo hunt for mRNAs in the image */
static void hunt(double u, double t) {
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, s = R.s, dpr = R.dpr, on = part(u, 0, .1), out = 1 - smooth(part(u, 1.04, 1.22)), others = 1 - smooth(part(u, .86, 1.0)), run = (u - .02) / .68, z0 = MIN(W, H) * .98 / 512;
    View v = close_up(u, .65, 1.02, z0, -.35, .48);
    struct { double x, y, dir, r; } eat[5];
    for (int k = 0; k < 5; k++) {
        At a = M.ways[k] < 4 ? (At){ 0, 0 } : on_way(k, run), b = M.ways[k] < 4 ? a : on_way(k, run + .012), p = view_at(&v, a.x, a.y), q = view_at(&v, b.x, b.y);
        double m = smooth(part(u, .72 + .015 * k, 1.02 + .02 * k)), dir = run < .985 ? atan2(q.y - p.y, q.x - p.x) : PI / 2 + v.roll;
        if (m > 0) { p.x = CLAMP(p.x, -W * .1, W * 1.1); p.y = CLAMP(p.y, -H * .1, H * 1.1); }
        eat[k].x = mix(p.x, lx(EATER[k][0]), m); eat[k].y = mix(p.y, ly(EATER[k][1]), m);
        eat[k].dir = dir + tau_near(EATER[k][2] * TAU / 360 - dir) * m; eat[k].r = mix(17 * z0, 28 * s, m);
    }
    for (int n = 0; n < h->cells; n++) {
        double a = on * (chosen(n) ? out : others);
        At p = view_at(&v, X.cell[n].x, X.cell[n].y);
        if (M.odd[n]) continue;
        cell(n, p.x, p.y, v.z, v.roll, a * .75 * (chosen(n) ? part(u, .7, .95) : .28), a * .8, a * .45);
    }
    double r = CLAMP(v.z * 4.4, 7.5 * dpr, 15 * dpr);
    for (int i = 0; i < h->spots; i++) {
        const Spot *p = &X.spot[i];
        double te = M.eaten[i], a = on * (p->own ? 1 : others);
        if (X.spot[i].lost) continue;
        At e = view_at(&v, p->x, p->y);
        if (p->own && u > .98) { own_spot(u, 1.02, i, e, 1); continue; }
        if (u > te + .06 || a <= 0) continue;
        if (u >= te) { double q = (u - te) / .06; shine(e.x, e.y, r * (1.5 + 2.6 * q), hex(0xc8ffd7), (1 - q) * .5); continue; }
        double pull = part(u, te - .035, te);
        pull *= pull;
        glow(mix(e.x, eat[M.eater[i]].x, pull), mix(e.y, eat[M.eater[i]].y, pull) + sin(u * 14 + i) * dpr, r * (1 - .5 * pull), p->channel, a * .95);
    }
    double seen = on * (1 - part(u, 1.40, 1.48));
    for (int k = 0; k < 5; k++) shine(eat[k].x, eat[k].y, eat[k].r * 4.4, hex(0x28ff78), seen * 1.0 * (1 - part(u, 1.0, 1.2)));
    finish(u, 1.02, t);
    if (seen > 0) for (int k = 0; k < 5; k++) {
        Op o = op_round(OP_PIE, eat[k].x, eat[k].y, eat[k].r, seen, u < 1.2 ? hex(0x22c862) : EATS);
        disc(eat[k].x, eat[k].y, eat[k].r, (Rgb){ 4 / 255.0f, 9 / 255.0f, 20 / 255.0f }, .8 * seen * (1 - part(u, 1.0, 1.2)));
        o.s = (float)(.78 * mix(.5 + .5 * cos(u * 34 + k * 2), .5 + .5 * cos(t * 9 + k * 1.7), part(u, .95, 1.1)));
        o.p = (float)cos(eat[k].dir); o.q = (float)sin(eat[k].dir); o.cx = cosf(o.s); o.cy = sinf(o.s);
        op_add(o);
    }
}

/* 15. fishing for FISH */
static void swimmer(double u, double x, double y, double dir, double size, Rgb c, double a, int i) {                  /* an mRNA with a waving tail */
    int first = R.seg.n;
    At was = { x, y };
    for (int j = 1; j <= 14; j++) {
        double v = j / 14.0, w = sin(v * 7 - u * 18 + i) * size * .30 * v, d = v * size * 1.7;
        At p = { x - cos(dir) * d - sin(dir) * w, y - sin(dir) * d + cos(dir) * w };
        seg(was.x, was.y, p.x, p.y, 1, 0);
        was = p;
    }
    neon(first, size * .085, c, a * .8);
    shine(x, y, size * .62, c, a);
}
static void fishing(double u, double t) {
    const double BITE = .44;
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, dpr = R.dpr, on = part(u, 0, .12), out = 1 - smooth(part(u, 1.04, 1.22)), sea = on * (1 - smooth(part(u, .72, .95))), landx = lx(LBX), landy = ly(LBY), lowx = W * .47, lowy = H * .60;
    double pull = smooth(part(u, BITE + .08, .90)), sway = sin(u * 5) * W * .022 * (1 - pull), tug = u > BITE ? sin((u - BITE) * 28) * H * .012 * (1 - part(u, BITE, BITE + .2)) + H * .05 * sin(PI * part(u, BITE, BITE + .12)) : 0;
    double hx = mix(lowx, landx, pull) + sway, leave = smooth(part(u, .92, 1.06)), hy = mix(mix(-H * .12, lowy, slow_end(part(u, .04, .36))) + tug, landy, pull) - leave * H * .8, size = MIN(W, H * 1.2) * .042;
    shine(W * .5, -H * .1, MAX(W, H) * .85, hex(0x1450b4), .22 * sea);
    for (int i = 0; i < 5; i++) {                          /* light from above */
        double x = W * (.1 + .2 * i + .02 * sin(u * 3 + i)), w = W * (.05 + .05 * chance(i + 2)), low = H * mix(.8, 1.1, chance(i + 6)), slant = W * .16;
        for (int j = 0; j < 7; j++) {                      /* seven on top of each other, for a soft edge */
            double e = w * j / 14, f = w * 3.0 * j / 14;
            int first = R.seg.n;
            const At p[4] = { { x + e, 0 }, { x + w - e, 0 }, { x + w * 2 - slant - f, low }, { x - w - slant + f, low } };
            for (int k = 0; k < 4; k++) seg(p[k].x, p[k].y, p[(k + 1) % 4].x, p[(k + 1) % 4].y, 1, 0);
            area(first, hex(0x3c8cff), .034 * sea, true, low);
        }
    }
    for (int i = 0; i < 26; i++) {                         /* bubbles */
        double v = fmod(chance(i + 80) + u * (.16 + .2 * chance(i + 81)), 1), r = MIN(W, H) * mix(.003, .010, chance(i + 82)), x = W * chance(i + 83) + sin(v * 14 + i) * r * 2, y = H * (1.05 - 1.1 * v);
        circle(x, y, r, 1.3 * dpr, hex(0x9fd0ff), .38 * sea);
        shine(x - r * .3, y - r * .3, r * .9, hex(0xc8e6ff), .5 * sea);
    }
    for (int i = 0; i < 22; i++) {
        double near = .4 + 1.3 * chance(i + 60) * chance(i + 60), x = W * (fmod(chance(i) * 1.3 + .10 * near * u, 1.3) - .15), y = H * chance(i + 9) * 1.05 + sin(u * 5 + i) * H * .01, a = sea * (near > 1.2 ? .35 : .75);
        cell(some_cell(i + 21), x, y, near * MAX(W, H) / 640, chance(i) * 6 + u * .5 * (chance(i + 2) - .5), a * .5, a, a * .5);
    }
    hero_cells(smooth(part(u, .66, .9)) * out);
    double scare = slow_end(part(u, BITE, BITE + .5)), wide = 1 + scare * .8;
    for (int i = 1; i < 17; i++) {
        double a = chance(i + 40) * TAU, r = .16 + .34 * chance(i + 41), x = lowx + cos(a + u * .3) * W * r * wide, y = lowy - H * .06 + sin(a + u * .3) * H * r * .9 * wide;
        swimmer(u, x, y, scare > 0 ? a : a + PI / 2 + .5 * sin(u * 4 + i * 2), size * mix(.7, 1.1, chance(i + 4)), SPOT_RGB[i % 3], sea * .9, i);
    }
    double near = smooth(part(u, .16, BITE)), holdx = hx + size * .1, holdy = hy + size * .75;                       /* the one that bites */
    if (u < .93) swimmer(u, mix(lowx + W * .33, holdx, near), mix(lowy + H * .14 - sin(near * PI) * H * .12, holdy, near), u < BITE ? atan2(-H * .1 * (1 - near) - .001, -W * .3) : -PI / 2 + .5 * sin(u * 20) * (1 - part(u, .6, .92)), size * 1.7, hex(0xff5f4c), on, 0);
    double splash = part(u, BITE, BITE + .3), home = part(u, .93, 1.14);
    if (splash > 0 && splash < 1) { circle(holdx, holdy, size * 5 * slow_end(splash), 5 * dpr * (1 - splash), hex(0xffe0b0), 1 - splash); shine(holdx, holdy, size * 5, hex(0xffbe78), (1 - splash) * .9); }
    if (home > 0 && home < 1) shine(landx, landy, 420 * R.s * (1 + home), hex(0xff6e50), (1 - home) * .9);
    if (leave < 1) {                                       /* the line and the hook */
        int first = R.seg.n;
        double r = size * .46, x0 = hx - sway * 1.2, x1 = hx - sway * .6, y1 = hy * .5;
        At was = { x0, -10 };
        for (int i = 1; i <= 16; i++) { double v = i / 16.0, w = 1 - v; At p = { w * w * x0 + 2 * v * w * x1 + v * v * hx, w * w * -10 + 2 * v * w * y1 + v * v * hy }; seg(was.x, was.y, p.x, p.y, 1, 0); was = p; }
        for (int i = 0; i <= 14; i++) { double a = PI * .95 * i / 14; At p = { hx - r + r * cos(a), hy + r + r * sin(a) }; seg(was.x, was.y, p.x, p.y, 1, 0); was = p; }
        neon(first, 2 * dpr, hex(0xdbeaff), on * (1 - leave));
        circle(hx, hy - 2 * dpr, 3.2 * dpr, 1.6 * dpr, hex(0xdbeaff), on * (1 - leave));
    }
    for (int i = 0; i < h->spots; i++) if (X.spot[i].own) { Pt p = in_hero(&X.spot[i], RM / 33.5 * R.s); double t0 = .74 + .16 * chance(i); own_spot(u, 1.02, i, (At){ p.x, p.y }, part(u, t0, t0 + .04)); }
    finish(u, 1.02, t);
}

/* 16. the cells as a school of fish */
static At school_way(double v) { double a = -.2 + 3.7 * v; return (At){ R.w * (.5 + .16 * sin(a * 1.05)), R.h * (.46 + .11 * sin(a * 2.0 + .5)) }; }
static void school(double u, double t) {
    static const u32 TAIL[3] = { 0xff46eb, 0xffb428, 0x3cf08c };
    double W = R.w, H = R.h, s = R.s, out = 1 - smooth(part(u, 1.05, 1.26)), on = part(u, 0, .1);
    int n = MIN(92, colony_plan.n), order[MEMBERS];
    for (int i = 0; i < n; i++) { int j = i; while (j > 0 && chance(order[j - 1] + 29) > chance(i + 29)) { order[j] = order[j - 1]; j--; } order[j] = i; }       /* the nearest ones last */
    for (int o = 0; o < n; o++) {
        int i = order[o];
        const Member *c = &colony_plan.m[i];
        double r = sqrt(chance(i + 7)), a0 = chance(i + 13) * TAU, late = .10 * chance(i + 19) + .10 * r * (.5 + .5 * cos(a0)), w = r * (1 + .22 * sin(u * 6 + i)), m0 = .12 * chance(i + 23), m = smooth(part(u, .54 + m0, .86 + m0)), depth = .75 + .5 * chance(i + 29);
        At p = school_way(u - late), q = school_way(u - late + .01);
        double d = atan2(q.y - p.y, q.x - p.x), x = mix(p.x + w * cos(a0) * MIN(W, H * 1.5) * .34, lx(c->x), m), y = mix(p.y + w * sin(a0) * H * .32, ly(c->y), m);
        double k = c->k * s * mix(1.2 * depth, 1, m), dir = mix(d + .22 * sin(u * 14 + i), floor((d - c->turn) / TAU + .5) * TAU + c->turn, m), flash = pow(MAX(0, cos(d * 2 + 1.1)), 6) * (1 - m), a = on * out * mix(.75 * depth, 1, m), L = 62 * s * mix(1.25 * depth, 1, m);
        if (m < .9) {                                      /* a tail that beats, two fins and an eye */
            double wag = .45 * sin(u * 18 + i * 1.3), T = 1 - m / .9, l = L * T;
            int first = R.seg.n;
            At was = { x - l * .70 * cos(d), y - l * .70 * sin(d) }, root = was;
            for (int g = 1; g <= 22; g++) {                /* around the tail: up one side, along the notch, down the other */
                static const double AT[5][2] = { { .70, 0 }, { 1.35, .13 }, { 2.05, .42 }, { 1.62, .0 }, { 2.05, -.42 } };
                double f = g / 22.0 * 5, e = f - (int)f; int k = MIN(4, (int)f), next = (k + 1) % 5;
                if (g == 22) { k = 4; e = 1; next = 0; }
                double far = mix(AT[k][0], AT[next][0], e), side = mix(AT[k][1], AT[next][1], e) + (k == 4 ? -.05 * sin(PI * e) : k == 0 ? .02 * sin(PI * e) : 0), b = d + PI + side + wag * (far - .7) * .7;
                At p1 = { x + l * far * cos(b), y + l * far * sin(b) };
                seg(was.x, was.y, p1.x, p1.y, 1, 0);
                was = p1;
            }
            seg(was.x, was.y, root.x, root.y, 1, 0);
            area(first, hex(TAIL[i % 3]), a * 1.05 * T, false, 0);
        }
        disc(x, y, L * .70, (Rgb){ 6 / 255.0f, 10 / 255.0f, 22 / 255.0f }, .82 * on * out * (1 - part(m, .8, 1)));      /* hides the fish behind it */
        glow(x, y, L * 1.5, BLUE, a * .3);
        shine(x, y, L * 1.9, hex(0xbedcff), a * flash * .45);
        cell(c->cell, x, y, k, dir, a * .75, a * .8, a * (.4 + .5 * flash));
        if (m < .8) { double ex = x + L * .52 * cos(d - .5), ey = y + L * .52 * sin(d - .5), e = (1 - m / .8) * on; disc(ex, ey, L * .17, hex(0xf4fbff), e); disc(ex, ey, L * .09, hex(0x05070c), e); }
    }
    finish(u, 1.0, t);
}

/* 17. fireworks of FISH spots over a skyline of cells */
static void rocket(double u, double x, double y, double t0, int c, double length) {
    double v = part(u, t0 - length, t0);
    if (v > 0 && v < 1) for (int j = 0; j < 12; j++) {
        double w = slow_end(MAX(0, v - j * .03)), px = x + sin(w * 9) * 4 * R.dpr, py = mix(R.h * .9, y, w), r = (17 - j) * R.dpr, a = (1 - j / 12.0) * .9;
        if (j) shine(px, py, r, hex(0xffbe6e), a); else glow(px, py, r, c, a);
    }
}
static void fireworks(double u, double t) {
    static const struct { double t, x, y; int c; double r; } SHOW[4] = { { .0, .20, .28, 0, .23 }, { .15, .77, .24, 1, .26 }, { .30, .47, .30, 2, .24 }, { .45, .86, .40, 0, .22 } };
    double W = R.w, H = R.h, dpr = R.dpr, on = part(u, 0, .1), low = 1 - smooth(part(u, .80, 1.0)), fall = H * .16, light = 0;
    for (int f = 0; f < 4; f++) {
        double x = W * SHOW[f].x, y = H * SHOW[f].y, big = MIN(W, H * 1.3) * SHOW[f].r, v = part(u, SHOW[f].t + .1, SHOW[f].t + .64);
        int c = SHOW[f].c;
        rocket(u, x, y, SHOW[f].t + .1, c, .13);
        if (u > SHOW[f].t + .1) light += MAX(0, 1 - fabs(part(u, SHOW[f].t + .1, SHOW[f].t + .5) - .05) * 3);
        if (v <= 0 || v >= 1) continue;
        glow(x, y, big * .9 * (1 - v * .5), c, pow(1 - v, 6) * .9);
        shine(x, y, big * .35, hex(0xffffff), pow(1 - part(v, 0, .25), 2));
        for (int i = 0; i < 130; i++) {
            int seed = f * 137 + i;
            double a = chance(seed) * TAU, up = 2 * chance(seed + 500) - 1, r = sqrt(1 - up * up) * (.85 + .3 * chance(seed + 900)), left = pow(1 - v, .55);
            for (int j = 0; j < 9; j++) {
                double w = MAX(0, v - j * .016), d = big * slow_end(w) * r;
                if (j && w <= 0) break;
                glow(x + d * cos(a), y + d * sin(a) + fall * w * w, 17 * dpr * (1 - j * .09), i % 7 ? c : (c + 1) % 3, left * (j ? .42 * (1 - j / 9.0) : .75 + .25 * sin(u * 26 + i * 2)));
            }
        }
    }
    for (int b = 0; b < 2; b++) {                          /* the last two stay: a ring for the mother and one for the bud */
        double x = lx(b ? LBX : LMX), y = ly(b ? LBY : LMY), r = (b ? RB : RM) * R.s, t0 = b ? .78 : .68, v = part(u, t0, t0 + .3), gone = 1 - part(u, 1.1, 1.26);
        int c = b ? MAGENTA : GOLD, n = b ? 84 : 150;
        rocket(u, x, y, t0, c, .17);
        if (v <= 0 || gone <= 0) continue;
        glow(x, y, r * 1.7, c, pow(1 - v, 5) * .9);
        shine(x, y, r * .6, hex(0xffffff), pow(1 - part(v, 0, .3), 2));
        for (int i = 0; i < n; i++) {
            bool edge = chance(i + 77) > .3;
            double a = i * TAU / n, full = edge ? 1 : .35 + .6 * chance(i + 78), left = gone * (edge ? 1 : 1 - part(v, .5, 1));
            for (int j = 0; j < 6; j++) { double d = r * slow_end(MAX(0, v - j * .03)) * full; glow(x + d * cos(a), y + d * sin(a), 21 * dpr * (1 - j * .13), edge ? c : GREEN, left * (j ? .4 * (1 - j / 6.0) * (1 - v) : .75 + .25 * sin(u * 24 + i * 1.7))); }
        }
    }
    light = MIN(1, light);
    if (low > 0) for (int row = 0; row < 2; row++) for (int i = 0; i < 15; i++) {     /* the skyline, lit by what bursts above it */
        double k = MAX(W, H * .9) / 15 / 46 * (row ? 1.2 : 1.05), x = W * (i + (row ? .5 : 0)) / 14, y = H * (row ? 1.01 : .97) - H * (row ? .05 : .15) * pow(chance(i + row * 50), 1.5), a = on * low * (row ? .75 : .45);
        int n = some_cell(i + row * 40 + 6);
        disc(x, y, 24 * k, (Rgb){ 3 / 255.0f, 4 / 255.0f, 8 / 255.0f }, a * 1.6);
        cell(n, x, y, k * 28 / reach_of(n, 16), chance(i + row * 9) * 6, a * (.2 + .45 * light), a * .7, a * (.25 + .45 * light));
    }
    finish(u, 1.02, t);
}

/* ---- three more in the maze ---- */
static void comet(const Path *w, double from, double to, double wide, Rgb c, double a) {     /* a tail of light, thinner and fainter to its end */
    if (a <= 0 || to <= from) return;
    int first = R.seg.n, n = CLAMP((int)((to - from) * 320), 6, 320);
    Pt p = round_along(w, from);
    for (int j = 1; j <= n; j++) {
        double f = (double)j / n;
        Pt e = round_along(w, mix(from, to, f));
        seg(lx(p.x), ly(p.y), lx(e.x), ly(e.y), f * f, wide * (.25 + .75 * f) * R.s);
        p = e;
    }
    Op o = lines_from(first, c, true);
    o.kind = OP_TRAIL; o.a = (float)a;
    lines_add(o);
}
static double nearest_on(const Path *w, double x, double y) {
    double best = 1e9, at = 0;
    for (int i = 0; i <= 800; i++) { Pt p = round_along(w, i / 800.0); double d = hypot(p.x - x, p.y - y); if (d < best) { best = d; at = i / 800.0; } }
    return at;
}
static double swell(double b) { return b <= 0 ? 0 : b >= 1 ? 1 : MAX(0, smooth(b) + .05 * sin(b * 16) * (1 - b)); }
static Logo maze_logo(double u) {                          /* the last part is the same for all three */
    return (Logo){ .mother = 1, .maze = 1, .glow = 1, .fill = smooth(part(u, 1.12, 1.40)), .centre = bounce(part(u, 1.02, 1.18)), .crumbs = part(u, 1.0, 1.1) };
}
static void bud_dots(Logo *l, double u, double at) {       /* six mRNAs come through the neck and spread in the bud */
    Pt neck = round_along(&X.list[intro_header.walls], 1);
    for (int i = 0; i < 6; i++) {
        double t0 = at + i * .022, e = bounce(part(u, t0, t0 + .2));
        if (u > t0) l->dot[l->dots++] = (Dot){ mix(neck.x, BUD_DOT[i].x, e), mix(neck.y, BUD_DOT[i].y, e), 1 };
    }
}
static void red_glow(const Logo *l) { for (int i = 0; i < l->dots; i++) glow(lx(l->dot[i].x), ly(l->dot[i].y), 95 * R.s * l->dot[i].k, RED, .75 * (1 - l->fill)); }

/* 18. the chase: one mRNA runs for the bud, all eaters behind it */
static void chase(double u, double t) {
    static double stop[5]; static int order[5]; static bool known;
    const Path *way = &X.list[intro_header.walls];
    if (!known) {                                          /* who has the furthest place to go to runs in front */
        for (int i = 0; i < 5; i++) {
            double at = nearest_on(way, EATER[i][0], EATER[i][1]); int j = i;
            while (j > 0 && stop[j - 1] < at) { stop[j] = stop[j - 1]; order[j] = order[j - 1]; j--; }
            stop[j] = at; order[j] = i;
        }
        known = true;
    }
    double s = R.s, in = part(u, 0, .1), q = part(u, .10, .86), run = mix(.40, 1, mix(q, smooth(q), .35)), born = in * (1 - part(u, 1.02, 1.12));
    glow(lx(LMX), ly(LMY), 330 * s * (1 + .06 * sin(u * 16)), BLUE, born * .75);
    nucleus(lx(LMX), ly(LMY), 9.5 * s, born, -.7 + u * .3);
    Logo l = maze_logo(u);
    double head[5], front = 0;
    for (int k = 0; k < 5; k++) { head[k] = MIN(MAX(.02, run - .052 - .042 * k), stop[k]); front = MAX(front, run - .052); }
    for (int i = 0; i < 104; i++) {                        /* the corridor is full of FISH spots */
        double v = .012 + i * .0095, on = bounce(part(u, .30 * v, .30 * v + .10)), left = 1 - part(front, v - .004, v + .004);
        Pt p = round_along(way, v);
        glow(lx(p.x), ly(p.y), 40 * s, i % 3, on * left * .95 * in * (1 - part(u, .84, .94)));
    }
    Shape sh = shape(swell(part(u, .76, .94)));
    l.bud = u > .76; l.glow = in;
    for (int k = 0; k < 5; k++) {
        double back = smooth(part(u, .90, 1.04)), home = EATER[order[k]][2] * TAU / 360, dir;
        Pt p = round_along(way, head[k]), e = round_along(way, head[k] + .004);
        dir = atan2(e.y - p.y, e.x - p.x);
        l.eater[l.eaters++] = (Eater){ mix(p.x, EATER[order[k]][0], back), mix(p.y, EATER[order[k]][1], back), dir + tau_near(home - dir) * back, 1.12 * bounce(part(u, .04 + .02 * k, .2 + .02 * k)) - .12 * back, mix(.5 + .5 * cos(u * 40 + k * 1.3), chew(t, k), back) };
    }
    for (int i = 0; i < 5; i++) l.dot[l.dots++] = (Dot){ ROUTE_DOT[i].x, ROUTE_DOT[i].y, bounce(part(u, .88 + .025 * i, 1.04 + .025 * i)) };
    bud_dots(&l, u, .86);
    Pt me = round_along(way, run);
    bool running = u < .86;
    logo(&(Logo){ .mother = l.mother, .bud = l.bud, .maze = l.maze, .fill = l.fill, .glow = l.glow }, &sh);
    if (running) comet(way, MAX(0, run - .06 * part(u, .1, .2)), run, 17, (Rgb){ 1, .27f, .22f }, .8 * in);
    for (int k = 0; k < 5; k++) shine(lx(l.eater[k].x), ly(l.eater[k].y), 105 * s, hex(0x28ff78), .6 * in * (1 - part(u, 1.0, 1.12)));
    if (running) l.dot[l.dots++] = (Dot){ me.x, me.y, 1.35 * bounce(part(u, 0, .12)) };
    red_glow(&l);
    marks(&l);
}

/* 19. the lantern: the maze is dark, and only the mRNAs carry light */
static void lantern(double u, double t) {
    const Path *way = &X.list[intro_header.walls];
    double s = R.s, in = part(u, 0, .16), wave = 1500 * smooth(part(u, .60, 1.0)), whole = part(u, .96, 1.03), born = part(u, .56, .66) * (1 - part(u, 1.04, 1.14)), go = smooth(part(u, .0, .92));
    Logo l = maze_logo(u);
    for (int i = 0; i < 11; i++) {
        double end = i < 5 ? X.stop[i] : 1, there = .80 + .028 * (i - 5), v = MAX(.01, i < 5 ? end - .30 * (1 - go) : end - (.30 + .062 * (i - 5)) * (1 - part(u, 0, there))), e = i < 5 ? bounce(part(u, .84 + .02 * i, 1.04 + .02 * i)) : bounce(part(u, there, there + .17));
        Pt p = round_along(way, v), home = i < 5 ? ROUTE_DOT[X.stop_at[i]] : BUD_DOT[i - 5];
        l.dot[l.dots++] = (Dot){ mix(p.x, home.x, e), mix(p.y, home.y, e), 1.25 - .25 * whole };
        comet(way, MAX(0, v - .035 * (i < 5 ? 1 - go : 1)), v, 12, SPOT_RGB[i % 3], .55 * in * (1 - part(u, i < 5 ? .84 : there, i < 5 ? .95 : there + .06)));
        double flicker = 1 + .06 * sin(u * 22 + i * 2);
        glow(lx(l.dot[i].x), ly(l.dot[i].y), 300 * s * flicker, i % 3, .34 * in * (1 - part(u, .9, 1.1)));
        glow(lx(l.dot[i].x), ly(l.dot[i].y), 90 * s, i % 3, .8 * in * (1 - part(u, 1.0, 1.1)));
    }
    glow(lx(LMX), ly(LMY), 420 * s, BLUE, born * .8);
    nucleus(lx(LMX), ly(LMY), 9.5 * s, born, -.7 + u * .3);
    for (int i = 0; i < 5; i++) {                          /* the eaters wait in the dark */
        double seen = part(wave, hypot(EATER[i][0] - LMX, EATER[i][1] - LMY) - 40, hypot(EATER[i][0] - LMX, EATER[i][1] - LMY) + 160);
        for (int k = 0; k < 11; k++) seen = MAX(seen, part(hypot(l.dot[k].x - EATER[i][0], l.dot[k].y - EATER[i][1]), 240, 110));
        l.eater[l.eaters++] = (Eater){ EATER[i][0], EATER[i][1], EATER[i][2] * TAU / 360, seen, chew(t, i) };
    }
    Shape sh = shape(swell(part(u, .73, .91)));
    if (whole < 1) {
        int first = R.seg.n;
        for (int w = -1; w < intro_header.walls; w++) {
            const Pt *p = w < 0 ? sh.m : X.list[w].p;
            int n = w < 0 ? sh.mn : X.list[w].n;
            for (int i = 0; i + 1 < n; i++) {
                int parts = MAX(1, (int)(hypot(p[i + 1].x - p[i].x, p[i + 1].y - p[i].y) / 24));
                for (int j = 0; j < parts; j++) {
                    double x0 = mix(p[i].x, p[i + 1].x, (double)j / parts), y0 = mix(p[i].y, p[i + 1].y, (double)j / parts), x1 = mix(p[i].x, p[i + 1].x, (j + 1.0) / parts), y1 = mix(p[i].y, p[i + 1].y, (j + 1.0) / parts);
                    double r = hypot(x0 - LMX, y0 - LMY), light = .025 + part(wave, r - 40, r + 160) + 1.2 * exp(-pow((r - wave) / 70, 2)) * born;
                    for (int k = 0; k < 11; k++) { double d2 = (x0 - l.dot[k].x) * (x0 - l.dot[k].x) + (y0 - l.dot[k].y) * (y0 - l.dot[k].y); if (d2 < 160000) light += 1.4 * exp(-d2 / 30000); }
                    seg(lx(x0), ly(y0), lx(x1), ly(y1), MIN(light, 1), (w < 0 ? 5 : 3.6) * s);
                }
            }
        }
        Op o = lines_from(first, NEON, true);
        o.kind = OP_TRAIL; o.a = (float)(.95 * in * (1 - whole));
        lines_add(o);
    }
    l.glow = whole; l.bud = u > .73;
    Logo lines = { .mother = 1, .bud = l.bud, .maze = 1, .fill = l.fill, .glow = l.glow };
    if (whole > 0) logo(&lines, &sh);
    else if (u > .73) logo(&(Logo){ .bud = 1, .glow = 1 }, &sh);
    else soften();
    if (whole > 0 && whole < 1 && u > .73) logo(&(Logo){ .bud = 1, .glow = 1 - whole }, &sh);
    for (int i = 0; i < l.dots; i++) l.dot[i].k *= bounce(part(u, .01 * i, .1 + .01 * i));
    marks(&l);
}

/* 20. the lock: the walls turn, click after click, until the way out is open */
static double lock_turn(double r, double u) {              /* how far a wall at this distance from the middle still has to turn */
    static const double AMOUNT[5] = { 2.4, -1.7, 2.0, -1.3, .9 };
    double left = 1 - (smooth(part(u, .08, .29)) + smooth(part(u, .33, .53)) + smooth(part(u, .57, .76))) / 3;
    return AMOUNT[CLAMP((int)((r - 110) / 120), 0, 4)] * left;
}
static Pt turned(double x, double y, double a) { double c = cos(a), q = sin(a), dx = x - LMX, dy = y - LMY; return (Pt){ (float)(LMX + dx * c - dy * q), (float)(LMY + dx * q + dy * c) }; }
static void lock(double u, double t) {
    static const double CLICK[3] = { .285, .525, .755 };
    const Path *way = &X.list[intro_header.walls];
    double s = R.s, in = part(u, 0, .12), born = in * (1 - part(u, 1.04, 1.14)), beat = 0;
    for (int i = 0; i < 3; i++) if (u > CLICK[i]) beat = MAX(beat, 1 - part(u, CLICK[i], CLICK[i] + .16));
    glow(lx(LMX), ly(LMY), 330 * s * (1 + .5 * beat), BLUE, born * (.7 + .3 * beat));
    nucleus(lx(LMX), ly(LMY), 9.5 * s * (1 + .1 * beat), born, -.7 + lock_turn(130, u));
    for (int i = 0; i < 3; i++) {
        double e = part(u, CLICK[i], CLICK[i] + .24);
        if (e > 0 && e < 1) for (int k = 0; k < 4; k++) circle(lx(LMX), ly(LMY), mix(110, RM, slow_end(e)) * s, (5 + 16 * k) * s, i == 2 ? hex(0xffd27a) : hex(0x5aa0ff), .13 * (1 - e));
    }
    Logo l = maze_logo(u);
    double beam = smooth(part(u, .74, .98)), bud = part(u, .85, 1.02);
    Shape sh = shape(swell(bud));
    l.bud = u > .85;
    if (u < .76) {                                         /* the walls on their way */
        int first = R.seg.n;
        for (int w = 0; w < intro_header.walls; w++) {
            const Path *p = &X.list[w];
            double r = 0;
            for (int i = 0; i < p->n; i++) r += hypot(p->p[i].x - LMX, p->p[i].y - LMY) / p->n;
            double a = lock_turn(r, u);
            for (int i = 0; i + 1 < p->n; i++) { Pt e = turned(p->p[i].x, p->p[i].y, a), f = turned(p->p[i + 1].x, p->p[i + 1].y, a); seg(lx(e.x), ly(e.y), lx(f.x), ly(f.y), 1, 0); }
        }
        soften();
        Op o = lines_from(first, NEON, true);
        static const float W[3] = { 26, 11, 3.5f }, A[3] = { .10f, .22f, .95f };
        for (int k = 0; k < 3; k++) { o.half[k] = (float)(W[k] * s); o.alpha[k] = (float)(A[k] * in); }
        lines_add(o);
        logo(&(Logo){ .mother = 1, .glow = in }, &sh);
    } else logo(&(Logo){ .mother = 1, .bud = l.bud, .maze = 1, .fill = l.fill, .glow = 1 }, &sh);
    if (beam > 0) {                                        /* the way out lights up */
        double fade = 1 - part(u, 1.0, 1.12);
        comet(way, 0, beam, 30, hex(0xffb43c), .20 * fade);
        comet(way, 0, beam, 11, hex(0xffd27a), .85 * fade);
        Pt p = round_along(way, beam);
        glow(lx(p.x), ly(p.y), 170 * s, GOLD, fade * (1 - part(u, .96, 1.04)));
    }
    for (int i = 0; i < 5; i++) {
        Pt d = turned(ROUTE_DOT[i].x, ROUTE_DOT[i].y, lock_turn(hypot(ROUTE_DOT[i].x - LMX, ROUTE_DOT[i].y - LMY), u));
        l.dot[l.dots++] = (Dot){ d.x, d.y, bounce(part(u, .03 * i, .14 + .03 * i)) };
        double a = lock_turn(hypot(EATER[i][0] - LMX, EATER[i][1] - LMY), u);
        Pt e = turned(EATER[i][0], EATER[i][1], a);
        l.eater[l.eaters++] = (Eater){ e.x, e.y, EATER[i][2] * TAU / 360 + a, bounce(part(u, .02 + .03 * i, .16 + .03 * i)), chew(t * 1.4, i) };
    }
    bud_dots(&l, u, .955);
    red_glow(&l);
    marks(&l);
}

/* ================================================================================================= playing it */
/* The first three films were made at their own pace, of 5 to 7 seconds. They are shown in under three: each row says which moment of the
   film comes at which moment on the screen. The slow openings are left out, the parts worth seeing get the most time.
   The last row is for all the later films: the story takes 1.9 seconds, the logo 0.8. */
enum { KEYS = 5 };
static const double PACE[INTRO_COLONY + 1][KEYS][2] = {
    { { 0, 1.0 }, { .5, 1.6 }, { 1.45, 3.45 }, { 1.85, 4.15 }, { 2.7, 5.4 } },
    { { 0, 1.42 }, { .45, 2.0 }, { 1.15, 2.65 }, { 1.65, 3.98 }, { 2.7, 5.75 } },
    { { 0, 1.75 }, { .85, 3.1 }, { 1.4, 4.0 }, { 1.8, 4.65 }, { 2.7, 5.7 } },
    { { 0, 0 }, { .5, .268 }, { 1.0, .537 }, { 1.9, 1.02 }, { 2.7, 1.58 } },
};
static const double FINISHED = 2.7, FADE_AT = 2.73, FADE = .27, SKIP = .15;         /* the logo is complete; the program appears */
static double curve(const double (*k)[2], double x) {              /* a smooth curve through the row that never runs back (Fritsch-Carlson) */
    if (x >= k[KEYS - 1][0]) return k[KEYS - 1][1] + x - k[KEYS - 1][0];
    double d[KEYS - 1], m[KEYS];
    for (int i = 0; i < KEYS - 1; i++) d[i] = (k[i + 1][1] - k[i][1]) / (k[i + 1][0] - k[i][0]);
    m[0] = d[0]; m[KEYS - 1] = d[KEYS - 2];
    for (int i = 1; i < KEYS - 1; i++) m[i] = 2 * d[i - 1] * d[i] / (d[i - 1] + d[i]);
    int i = 0;
    while (x > k[i + 1][0]) i++;
    double h = k[i + 1][0] - k[i][0], u = (x - k[i][0]) / h, v = 1 - u;
    return k[i][1] * (1 + 2 * u) * v * v + m[i] * h * u * v * v + k[i + 1][1] * u * u * (3 - 2 * u) - m[i + 1] * h * u * u * v;
}
double intro_length(void) { return FADE_AT + FADE; }
void intro_render(int kind, double x, u32 *pixels, int w, int h, double scale) {
    unpack();
    make_glows();
    if (!scratch_lock) scratch_lock = mutex_new();
    R.w = w; R.h = h; R.out = pixels; R.dpr = scale;
    R.s = MIN(w * .84 / 1922, h * .66 / 1470);
    R.ox = w / 2.0 - 983 * R.s; R.oy = h * .435 - 755 * R.s;
    R.op.n = R.seg.n = R.mixed.n = 0; R.texels = 0; R.softened = false;
    x = MAX(x, 0);
    double seconds = x, t = curve(PACE[kind < INTRO_COLONY ? kind : INTRO_COLONY], x);
    if (kind >= INTRO_COLONY) { x = t; t = x * 2.785; }
    name_at = part(seconds, FINISHED - .85, FINISHED - .05);
    R.light = (float)part(seconds, 0, .12);
    if (kind >= INTRO_COLONY) make_more();
    switch (kind) {
    case INTRO_DIVE: dive(t); break;
    case INTRO_FISH: fish(t); break;
    case INTRO_ESCAPE: escape(t); break;
    case INTRO_COLONY: colony(x, t); word(); break;
    case INTRO_STACK: stack(x, t); word(); break;
    case INTRO_SCOPE: scope(x, t); word(); break;
    case INTRO_DIVISION: division(x, t); word(); break;
    case INTRO_SEGMENTATION: segmentation(x, t); word(); break;
    case INTRO_COUNT: count(x, t); word(); break;
    case INTRO_LANDSCAPE: landscape(x, t); word(); break;
    case INTRO_BURST: burst(x, t); word(); break;
    case INTRO_CYCLE: cycle(x, t); word(); break;
    case INTRO_PETRI: petri(x, t); word(); break;
    case INTRO_HUNT: hunt(x, t); word(); break;
    case INTRO_CATCH: fishing(x, t); word(); break;
    case INTRO_SCHOOL: school(x, t); word(); break;
    case INTRO_FIREWORKS: fireworks(x, t); word(); break;
    case INTRO_CHASE: chase(x, t); word(); break;
    case INTRO_LANTERN: lantern(x, t); word(); break;
    default: lock(x, t); word(); break;
    }
    if (R.texels > R.texel_cap) { mem_free(R.texel); R.texel_cap = R.texels + R.texels / 2; R.texel = NEW_RAW(V4, R.texel_cap); }
    parallel_for(R.mixed.n, mix_job, NULL);
    parallel_for((h + BAND - 1) / BAND, band_job, NULL);
}

static struct { bool on; int kind; double start, fade, fade_time; u32 *last; size_t cap; } play;
void intro_start(int kind) {
    Guard g;
    if (TRY(&g)) { unpack(); make_glows(); guard_ok(&g); play.on = true; play.kind = CLAMP(kind, 0, INTRO_KINDS - 1); play.start = play.fade = -1; }
    else log_line("no start-up animation: %s", g.message);
}
void intro_stop(void) {
    play.on = false;
    mem_free(play.last); play.last = NULL; play.cap = 0;
}
bool intro_active(void) { return play.on; }
static double fade_start(void) { return play.fade >= 0 ? play.fade : play.start + FADE_AT; }
bool intro_covers(void) { return play.on && (play.start < 0 || now() < fade_start()); }
void intro_skip(void) {
    if (!play.on) return;
    if (play.start < 0) { intro_stop(); return; }
    if (intro_covers()) { play.fade = now(); play.fade_time = SKIP; }
}
void intro_draw(u32 *pixels, int w, int h, double scale) {
    if (!play.on) return;
    double t = now();
    if (play.start < 0) { play.start = t; play.fade_time = FADE; }
    double gone = part(t, fade_start(), fade_start() + play.fade_time);
    if (gone >= 1) { intro_stop(); return; }
    Guard g;
    if (TRY(&g)) {
        if (gone <= 0) intro_render(play.kind, t - play.start, pixels, w, h, scale);
        else {                                             /* the last pictures over the program's own window */
            size_t n = (size_t)w * (size_t)h;
            if (play.cap < n) { mem_free(play.last); play.last = NEW_RAW(u32, n); play.cap = n; }
            intro_render(play.kind, t - play.start, play.last, w, h, scale);
            u32 a = (u32)(256 * (1 - smooth(gone))), b = 256 - a;
            for (size_t i = 0; i < n; i++) {
                u32 p = play.last[i], q = pixels[i];
                pixels[i] = 0xff000000u | ((((p & 0xff00ff) * a + (q & 0xff00ff) * b) >> 8) & 0xff00ff) | ((((p & 0xff00) * a + (q & 0xff00) * b) >> 8) & 0xff00);
            }
        }
        guard_ok(&g);
    } else { log_line("the start-up animation stopped: %s", g.message); play.on = false; }
}

int intro_field(u32 *px, i32 *label, int *spots) {
    unpack();
    for (int i = 0; i < intro_header.cells; i++) {
        const float *q = X.picture[0] + (size_t)i * CELL_P * CELL_P * PLANES;
        int x0 = X.cell[i].x - CELL_P / 2, y0 = X.cell[i].y - CELL_P / 2;
        for (int y = MAX(-y0, 0); y < MIN(CELL_P, INTRO_FIELD - y0); y++) for (int x = MAX(-x0, 0); x < MIN(CELL_P, INTRO_FIELD - x0); x++) {
            const float *p = q + (y * CELL_P + x) * PLANES;
            if (p[4] <= .0386f) continue;                  /* the edge of the cell in DIC */
            float grey = .4f * p[4], blue = .7f * p[3];
            size_t at = (size_t)(y0 + y) * INTRO_FIELD + (size_t)(x0 + x);
            px[at] = (u32)(255 * clamp01(grey + .7f * p[0] + .1f * blue)) << 16 | (u32)(255 * clamp01(grey + .7f * p[1] + .35f * blue)) << 8 | (u32)(255 * clamp01(grey + .7f * p[2] + blue));
            label[at] = i + 1;
        }
    }
    for (int i = 0; i < intro_header.spots; i++) {
        const Spot *p = &X.spot[i];
        i32 in = p->x >= 0 && p->y >= 0 && p->x < INTRO_FIELD && p->y < INTRO_FIELD ? label[p->y * INTRO_FIELD + p->x] : 0;
        if (in) spots[in - 1]++;
    }
    return intro_header.cells;
}
