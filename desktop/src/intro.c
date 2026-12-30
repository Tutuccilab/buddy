/* intro.c - the start-up animation (see intro.h).

   The first half of this file is a small renderer: a frame is a list of things to draw (glowing spots, cell pictures, lines,
   discs), and the window is cut into horizontal bands that are filled on all cores, in floating-point colours, so that many
   faint glows can be added up. The second half holds the films. tools/mkintro.py makes the data. */
#include <math.h>
#include <stdlib.h>
#include "intro.h"
#include "intro_data.h"
#include "deflate.h"

#define PI 3.14159265358979323846
#define TAU (2 * PI)
typedef float V4 __attribute__((vector_size(16), aligned(16)));
typedef struct { float x, y; } Pt;
typedef struct { float r, g, b; } Rgb;
const char *const intro_names[INTRO_KINDS] = { "dive", "fish", "escape", "colony", "stack", "microscope", "division" };

/* ================================================================================================= the data */
enum { PLANES = 5, MIPS = 4, MAX_LISTS = 64 };
typedef struct { int x, y; float nx, ny; bool nucleus; } Cell;
typedef struct { int x, y, z, channel; bool own; Pt to; float t0; } Spot;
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
    for (int i = 0; i < h->spots; i++, n += 4) X.spot[i] = (Spot){ n[0], n[1], n[2], n[3], false, { 0, 0 }, 0 };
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
typedef enum { OP_GLOW, OP_CELL, OP_LINES, OP_TRAIL, OP_RING, OP_DISC, OP_PIE, OP_CORNER, OP_BODY, OP_SHEET, OP_MASK } OpKind;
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
    double s, ox, oy, dpr;                                 /* the logo's units to pixels; the smallest spots grow with dpr */
} R;
enum { BAND = 32, STEPS = 512, SIZES = 12 };
enum { GREEN, GOLD, MAGENTA, BLUE, RED, GLOWS };
static const float GLOW_RGB[GLOWS][3] = { { 60, 255, 120 }, { 255, 196, 40 }, { 255, 70, 235 }, { 70, 130, 255 }, { 255, 50, 50 } };
static const float SIZE_PX[SIZES] = { 1.5f, 2, 2.7f, 3.6f, 5, 7, 10, 15, 24, 45, 100, 1e6f };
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
                for (int k = 0; k < 3; k++) a += o->alpha[k] * MIN(unit(o->half[k] + .5f - d), 2 * o->half[k]);
            }
            if (a <= 0) continue;
            if (o->clip_r > 0) a *= unit(o->clip_r + .5f - hypotf((float)x + .5f - o->clip_x, (float)y + .5f - o->clip_y));
            if (a > 0) paint(&row[x], c, a, o->add);
        }
    }
    (void)y1;
}
static void band_job(void *ctx, int band) {
    (void)ctx;
    Scratch *s = scratch_get();
    int y0 = band * BAND, y1 = MIN(y0 + BAND, R.h);
    const V4 ground = { 3 / 255.0f, 4 / 255.0f, 8 / 255.0f, 0 };
    for (int i = 0; i < R.w * (y1 - y0); i++) s->light[i] = ground;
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
                    else { float e = fabsf(d - o->clip_r), l = 0; for (int k = 0; k < 3; k++) l += o->alpha[k] * unit(o->half[k] + .5f - e); a *= l; }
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
        if (q[3] > 0) { float g = q[3], g2 = g * g; v += (V4){ .42f * g2, .62f * g * sqrtf(g), g, 0 } * v4(m->d); }
        t[k] = v + dic * v4(q[4]);
    }
}

/* ---- adding things to the frame ---- */
static void op_add(Op o) {
    if (o.x1 <= 0 || o.y1 <= 0 || o.x0 >= (float)R.w || o.y0 >= (float)R.h) return;
    PUSH(R.op, o);
}
static Op op_round(OpKind kind, double x, double y, double r, double a, Rgb c) {
    float e = (float)r + 1;
    return (Op){ .kind = kind, .x = (float)x, .y = (float)y, .r = (float)r, .a = (float)a, .colour = c, .x0 = (float)x - e, .y0 = (float)y - e, .x1 = (float)x + e, .y1 = (float)y + e };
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
    static const float W[3] = { 17, 9, 3.5f }, A[3] = { .10f, .22f, .95f };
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
        Pt p = along(way->p, way->n, u);
        top.dot[top.dots++] = (Dot){ mix(p.x, home.x, e), mix(p.y, home.y, e), bounce(part(t, t0, t0 + .2)) };
        if (v > .0005) { tail[tails].from = MAX(0, u - MIN(v, .075)); tail[tails++].to = u; }
    }
    double q0 = start + .5;
    if (t > q0 && t < eaten) {                             /* one does not make it */
        double u = X.eaten * slow_end(part(t, q0, eaten - .25));
        Pt p = along(way->p, way->n, u);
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
        Pt p = along(way->p, way->n, mix(tail[i].from, tail[i].to, (double)j / BITS)), e = along(way->p, way->n, mix(tail[i].from, tail[i].to, f));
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

/* ================================================================================================= the four later films
   u: seconds on the screen; t: the clock of the eaters in the logo, that runs on at the pace of the first films */
static void finish(double u, double at, double t) {        /* the logo builds up from the moment at, in half a second */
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
static struct { Member m[MEMBERS]; int n, good[64], goods; } colony_plan;                    /* good: whole cells with a nucleus */
static void plan_colony(void) {
    const double STEP = 148;
    double reach[64], sorted[64];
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
    double s = R.s = s0 * exp(mix(log(4.6), 0, k));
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
    double W = R.w, H = R.h, fall = smooth(part(u, .6, .82)), k = smooth(part(u, .66, 1.06)), tilt = mix(1.08, 0, smooth(part(u, .58, .95))), roll = mix(h->rot - 2.0 + .35 * u, h->rot, smooth(part(u, .5, 1.05)));
    Camera m = { .f = 1.15 * MIN(W, H * 1.25), .c = cos(roll), .q = sin(roll), .ct = cos(tilt), .st = sin(tilt), .tx = mix(256, h->hero[0], k), .ty = mix(256, h->hero[1], k),
                 .cx = mix(W / 2, lx(LMX), k), .cy = mix(H / 2, ly(LMY), k) };
    m.D = exp(mix(log(m.f / (MIN(W, H * 1.3) / 760)), log(m.f / (RM / 33.5 * R.s)), k));
    double tall = 330 * (1 - fall), sheet = mix(.62, -.62, part(u, .06, .58)), others = 1 - smooth(part(u, .84, 1.0)), own = 1 - smooth(part(u, 1.02, 1.2)), flash = part(u, .74, .82) * (1 - part(u, .82, 1.0));
    double planes = others * part(u, 0, .12);
    static const double CORNER[4][2] = { { 0, 0 }, { 512, 0 }, { 512, 512 }, { 0, 512 } };
    for (int i = 0; i < 10; i++) {                         /* nine planes, and the sheet of light */
        bool light = i == 9;
        if (planes <= 0 || (light && u >= .62)) continue;
        double z = light ? sheet : (i - 4) / 8.0, lit = MAX(0, 1 - fabs(z - sheet) * 9), a = planes * (.28 + .9 * lit + flash), wide = (1 + lit) * R.dpr;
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
        double a = p->own ? 1 - part(u, 1.12, 1.24) : others, z = CLAMP((p->z - 20) / 19.0 + (chance(i + 5) - .5) * .12, -.5, .5), on = part(-sheet, -z - .03, -z + .03);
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
    static const double CLICK[4] = { .38, .50, .60, .70 };
    static const Rgb TINT[4] = { { .275f, .510f, 1 }, { .235f, 1, .471f }, { 1, .769f, .157f }, { 1, .275f, .922f } };
    const IntroHeader *h = &intro_header;
    double W = R.w, H = R.h, s = R.s, go = smooth(part(u, .8, 1.06)), wide = .455 * MIN(W, H), rim = mix(wide, RM * s, go), cx = mix(W / 2, lx(LMX), go), cy = mix(H / 2, ly(LMY), go), kk = RM / 33.5 * s;
    double z = exp(mix(log(wide / 236), log(kk), go)), aim = smooth(part(u, .78, .98)), tx = mix(256, h->hero[0], aim), ty = mix(256, h->hero[1], aim), roll = mix(h->rot - .7, h->rot, smooth(part(u, .74, 1.06))), c = cos(roll), q = sin(roll);
    double focus = u < .2 ? 30 * (1 - smooth(u / .2)) : u < .27 ? -8 * smooth((u - .2) / .07) : -8 * (1 - smooth(part(u, .27, .36))), soft = fabs(focus) * z;       /* a little too far, then back */
    double out = 1 - smooth(part(u, 1.04, 1.22)), dic = mix(1, .3, part(u, .37, .43)), lamp = part(u, 0, .1) * (1 - part(u, .36, .42)) * 62 / 255, flash[4];
    Op o = op_round(OP_DISC, cx, cy, rim, out, (Rgb){ (float)(lamp * .8), (float)(lamp * .95), (float)lamp });
    o.add = true;
    if (lamp > 0) op_add(o);
    for (int i = 0; i < 4; i++) {
        flash[i] = part(u, CLICK[i], CLICK[i] + .02) * (1 - part(u, CLICK[i] + .02, CLICK[i] + .16));
        o.colour = TINT[i]; o.a = (float)(.2 * flash[i]);
        if (o.a > 0) op_add(o);
    }
    double dapi = part(u, .38, .41);
    int copies = soft < .8 ? 1 : (int)MIN(22, 5 + soft * 800 / MIN(W, H));                       /* out of focus: many faint pictures next to each other */
    for (int n = 0; n < h->cells; n++) {
        const Cell *e = &X.cell[n];
        double a = e->x - tx, b = e->y - ty, x = cx + (a * c - b * q) * z, y = cy + (a * q + b * c) * z;
        if ((n == X.hero_bud && u > .97) || hypot(x - cx, y - cy) > rim + 50 * z) continue;
        if (dapi > 0 && e->nucleus) glow(x + (e->nx * c - e->ny * q) * z, y + (e->nx * q + e->ny * c) * z, z * 24 * (1 + flash[0]), BLUE, dapi * out * (.4 + .5 * flash[0]));
        if (copies == 1) cell(n, x, y, z, roll, out * .75 * part(u, .5, .76), dapi * out, dic * out);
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
            if (p->own != (own == 1) || on <= 0 || (own && in_bud(p) && u <= 1.03)) continue;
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
    double grown = smooth(part(u, .06, .7)), size = mix(.10, 1, grown) * (1 + .05 * sin(u * 30) * (1 - part(u, .6, .9))), on = part(u, 0, .12) * out, place = mix(RM * .86, D, grown);
    cell(X.hero_bud, lx(LMX + ux * place), ly(LMY + uy * place), kk * size, h->rot, on * .75 * part(u, .2, .6), 0, on * .5 * part(u, .04, .1));
    cell(X.hero, lx(LMX), ly(LMY), kk * (1 + .012 * sin(u * 14)), h->rot, on * .6, 0, on * .5);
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
        x += sin(u * 23 + i * 1.7) * 9 * s; y += cos(u * 19 + i * 2.9) * 9 * s;
        glow(mix(x, lx(p->to.x), q), mix(y, ly(p->to.y), q), 12 * R.dpr * mix(1.3, 1, view) * (1 + 1.4 * (1 - part(u, t0, t0 + .15))), p->channel, born * (1 - part(u, 1.12, 1.24)));
    }
    R.s = s0; R.ox = ox0; R.oy = oy0;
    finish(u, 1.0, t);
}

/* ================================================================================================= playing it */
/* The first three films were made at their own pace, of 5 to 7 seconds. They are shown in under two: each row says which moment of the
   film comes at which moment on the screen. The slow openings are left out, the parts worth seeing get the most time. */
enum { KEYS = 5 };
static const double PACE[INTRO_COLONY][KEYS][2] = {
    { { 0, 1.0 }, { .28, 1.6 }, { .85, 3.45 }, { 1.08, 4.15 }, { 1.58, 5.4 } },
    { { 0, 1.42 }, { .25, 2.0 }, { .66, 2.65 }, { .95, 3.98 }, { 1.58, 5.75 } },
    { { 0, 1.75 }, { .5, 3.1 }, { .82, 4.0 }, { 1.05, 4.65 }, { 1.58, 5.7 } },
};
static const double FINISHED = 1.58, FADE_AT = 1.8, FADE = .2, SKIP = .15;         /* the logo is complete; the program appears */
static double film_time(int kind, double x) {              /* a smooth curve through the row that never runs back (Fritsch-Carlson) */
    const double (*k)[2] = PACE[kind];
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
    R.op.n = R.seg.n = R.mixed.n = 0; R.texels = 0;
    x = MAX(x, 0);
    double t = kind < INTRO_COLONY ? film_time(kind, x) : x * 2.785;
    name_at = part(x, FINISHED - .62, FINISHED - .02);
    R.light = (float)part(x, 0, .12);
    switch (kind) {
    case INTRO_DIVE: dive(t); break;
    case INTRO_FISH: fish(t); break;
    case INTRO_ESCAPE: escape(t); break;
    case INTRO_COLONY: colony(x, t); word(); break;
    case INTRO_STACK: stack(x, t); word(); break;
    case INTRO_SCOPE: scope(x, t); word(); break;
    default: division(x, t); word(); break;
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
