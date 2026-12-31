/* land.c - Spot tuning, Decompose: the image rises as a landscape in which brightness is height. Water rises to the level of
   the dense regions, so that only they stand out of it; the view flies to the one with the most molecules; its molecules are
   put on it in the order in which the decomposition found them; then the water sinks, every molecule is drawn as a peak of
   its own and the valleys between them open. The heights, the level, the places, the order and the size of a molecule are
   those of the calculation (EngineLand, engine.h); made for the eye are the pace, and that at the end the peaks get narrower and
   those that lie on top of each other are pulled apart for a moment. The result is in the layer list before this begins: a click, the wheel or a key ends it at once. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "land.h"
#include "stage.h"

typedef struct { float z, y, x; int region, order; float ay, ax, ty, tx; } Mol;       /* pixels of the land; region -1: a spot outside the regions; t: pulled apart, a: where it is drawn now */
typedef struct { int first, n; double y, x, reach; float top; } Reg;       /* the molecules of a region, their middle and how far they reach */
typedef struct { float x, y, h, r, g, b, s; } Vert;              /* on the canvas; h: height, one mRNA = 1; the colour with its light; s: light on the water */
enum { LEVELS = 4, BAND = 24, CELL = 24, MOST = 40 };
static struct {
    EngineLand *land;
    Color color;
    long as;
    int oy, ox;
    double start, end_at;
    Mol *mol; int n;
    Reg *reg; int regs, main;
    int *cell, *next; int ch, cw;  /* the molecules in squares of CELL pixels */
    float *level[LEVELS]; int lh[LEVELS], lw[LEVELS];           /* the land, and the land with the highest of every 2 x 2 pixels, and so on */
    float *height; float *tint; Vert *vert; float *low, *high; size_t room;
    int rows, cols;
    double cy, cx, span;           /* the view at the start: middle and pixels per screen pixel */
    float main_top;
} W;
static const Color HUES[8] = { 0xff3fd0ff, 0xffff4f9a, 0xffffc12e, 0xff7cf08c, 0xffa57bff, 0xffff8552, 0xff2ff0d0, 0xfff4f06a };

void land_end(void) {
    if (!W.land) return;
    engine_land_release(W.land);
    for (int i = 1; i < LEVELS; i++) free(W.level[i]);
    free(W.mol); free(W.reg); free(W.cell); free(W.next); free(W.height); free(W.tint); free(W.vert); free(W.low); free(W.high);
    memset(&W, 0, sizeof W);
    viewer_covered = viewer_no_fade = false;
}
static void place(double apart) {                            /* where every molecule is drawn now, and the squares */
    memset(W.cell, -1, sizeof(int) * (size_t)W.ch * (size_t)W.cw);
    for (int i = 0; i < W.n; i++) {
        Mol *m = &W.mol[i];
        m->ay = m->y + (m->ty - m->y) * (float)apart; m->ax = m->x + (m->tx - m->x) * (float)apart;
        int at = CLAMP((int)m->ay / CELL, 0, W.ch - 1) * W.cw + CLAMP((int)m->ax / CELL, 0, W.cw - 1);
        W.next[i] = W.cell[at]; W.cell[at] = i;
    }
}
/* molecules of a region that lie closer than their valleys need push each other away */
static void pull_apart(void) {
    double need = 3.7 * W.land->sigma_yx;
    for (int i = 0; i < W.n; i++) {
        Mol *m = &W.mol[i];
        double turn = m->order * 2.39996, d = m->region < 0 ? 0 : 0.05 * need * sqrt(m->order);
        m->ty = m->y + (float)(d * sin(turn)); m->tx = m->x + (float)(d * cos(turn));
    }
    for (int k = 0; k < W.regs; k++) {
        const Reg *g = &W.reg[k];
        int near[MOST * 2], n = 0;                            /* the others around, which stay */
        for (int i = 0; i < W.n && n < MOST * 2; i++) if (W.mol[i].region != k && fabs(W.mol[i].y - g->y) < g->reach + 5 * need && fabs(W.mol[i].x - g->x) < g->reach + 5 * need) near[n++] = i;
        for (int turn = 0; turn < 60 && g->n <= 200; turn++) for (int i = g->first; i < g->first + g->n; i++) {
            Mol *a = &W.mol[i];
            for (int j = g->first; j < g->first + g->n + n; j++) {
                bool own = j < g->first + g->n;
                if (own && j <= i) continue;
                Mol *b = &W.mol[own ? j : near[j - g->first - g->n]];
                double dy = b->ty - a->ty, dx = b->tx - a->tx, d = sqrt(dy * dy + dx * dx) + 1e-4;
                if (d >= need) continue;
                float by = (float)(dy / d * (need - d) * 0.5), bx = (float)(dx / d * (need - d) * 0.5);
                a->ty -= by; a->tx -= bx;
                if (own) { b->ty += by; b->tx += bx; }
            }
        }
    }
}
void land_show(EngineLand *land, Table spots, Table regions, int oy, int ox, Color c) {
    stage_end();
    land_end();
    int inside = 0;
    for (int k = 0; k < regions.n; k++) inside += (int)regions.v[(size_t)k * (size_t)regions.cols + 3];
    W.land = land;
    W.mol = calloc((size_t)spots.n + 1, sizeof *W.mol);
    W.reg = calloc((size_t)regions.n + 1, sizeof *W.reg);
    W.ch = land->h / CELL + 1; W.cw = land->w / CELL + 1;
    W.cell = malloc(sizeof(int) * (size_t)W.ch * (size_t)W.cw);
    W.next = malloc(sizeof(int) * ((size_t)spots.n + 1));
    if (!W.mol || !W.reg || !W.cell || !W.next || inside > spots.n) { land_end(); return; }
    W.n = spots.n; W.regs = regions.n; W.main = -1;
    for (int i = 0; i < spots.n; i++) {
        const i64 *p = spots.v + (size_t)i * (size_t)spots.cols;
        W.mol[i] = (Mol){ (float)p[0], (float)p[1] - (float)oy, (float)p[2] - (float)ox, -1, 0, 0, 0, 0, 0 };
    }
    int first = spots.n - inside;
    for (int k = 0; k < regions.n; k++) {
        Reg *g = &W.reg[k];
        g->first = first; g->n = (int)regions.v[(size_t)k * (size_t)regions.cols + 3];
        double y0 = 1e9, x0 = 1e9, y1 = -1e9, x1 = -1e9;
        for (int i = 0; i < g->n; i++) {
            Mol *m = &W.mol[first + i];
            m->region = k; m->order = i;
            y0 = MIN(y0, m->y); y1 = MAX(y1, m->y); x0 = MIN(x0, m->x); x1 = MAX(x1, m->x);
        }
        g->y = (y0 + y1) / 2; g->x = (x0 + x1) / 2; g->reach = MAX(y1 - y0, x1 - x0) / 2;
        first += g->n;
    }
    pull_apart();
    W.oy = oy; W.ox = ox; W.color = c; W.as = A.viewer->emptied;
    viewer_over = stage_draw;
    viewer_no_fade = true;
}

/* ---- the land under a point ---- */
static bool make_levels(void) {
    W.level[0] = W.land->v; W.lh[0] = W.land->h; W.lw[0] = W.land->w;
    for (int l = 1; l < LEVELS; l++) {
        int H = W.lh[l - 1], V = W.lw[l - 1], h = (H + 1) / 2, w = (V + 1) / 2;
        const float *a = W.level[l - 1];
        float *b = W.level[l] = malloc(sizeof(float) * (size_t)h * (size_t)w);
        if (!b) return false;
        W.lh[l] = h; W.lw[l] = w;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const float *p = a + (size_t)(2 * y) * (size_t)V + (size_t)(2 * x), *q = 2 * y + 1 < H ? p + V : p;
            int e = 2 * x + 1 < V;
            b[(size_t)y * (size_t)w + (size_t)x] = MAX(MAX(p[0], p[e]), MAX(q[0], q[e]));
        }
    }
    return true;
}
static inline void curve(float t, float *w) {               /* Catmull-Rom: smooth, and right on every pixel */
    w[0] = ((-t + 2) * t - 1) * t / 2; w[1] = ((3 * t - 5) * t * t + 2) / 2; w[2] = ((-3 * t + 4) * t + 1) * t / 2; w[3] = (t - 1) * t * t / 2;
}
static float land_at(int l, double y, double x) {            /* 0 outside */
    double k = 1 << l;
    y = (y + 0.5) / k - 0.5; x = (x + 0.5) / k - 0.5;
    int h = W.lh[l], w = W.lw[l], iy = (int)floor(y), ix = (int)floor(x);
    if (iy < 0 || ix < 0 || iy >= h || ix >= w) return 0;
    float a[4], b[4], s = 0;
    curve((float)(y - iy), a); curve((float)(x - ix), b);
    for (int j = 0; j < 4; j++) {
        const float *p = W.level[l] + (size_t)CLAMP(iy + j - 1, 0, h - 1) * (size_t)w;
        s += a[j] * (ix >= 1 && ix + 2 < w ? p[ix - 1] * b[0] + p[ix] * b[1] + p[ix + 1] * b[2] + p[ix + 2] * b[3]
                                          : p[MAX(ix - 1, 0)] * b[0] + p[ix] * b[1] + p[MIN(ix + 1, w - 1)] * b[2] + p[MIN(ix + 2, w - 1)] * b[3]);
    }
    return MAX(s, 0);
}

/* ---- one picture ---- */
typedef struct {
    double x0, y0, dx, dy;         /* the grid on the land */
    int rows, cols, lod; float blend;
    double cx, cy, scale, up;      /* the view: the middle, screen pixels per pixel, screen pixels per height of one mRNA */
    double yaw, pitch, dist, mx, my;
    double water, watery;          /* its level, and how much of it is there */
    double model, narrow, found;   /* 0 the image, 1 the peaks of the molecules; their width; how many are found of the main region */
    double tilt, apart, time, grow;             /* grow: the regions other than the main one get their peaks */
    int camr, camc;                /* the point of the grid under the eye */
    u32 *px; int pw; Rect c; double alpha;
    float cr, cg, cb, fine;
} Shot;
static void spot_on(const Shot *s, double y, double x, double h, double *sx, double *sy) {
    double X = (x - s->cx) * s->scale, Y = (y - s->cy) * s->scale, H = h * s->up, c = cos(s->yaw), n = sin(s->yaw);
    double a = X * c - Y * n, b = X * n + Y * c, p = s->dist / (s->dist - (b * sin(s->pitch) + H * cos(s->pitch)));
    *sx = s->mx + a * p; *sy = s->my + (b * cos(s->pitch) - H * sin(s->pitch)) * p;
}
static double shows(const Shot *s, const Mol *m) {           /* how much of this molecule has its own peak and colour */
    if (m->region < 0) return s->grow;
    if (m->region == W.main) return CLAMP(s->found - m->order, 0, 1);
    return s->grow;
}
static double hue(const Shot *s, const Mol *m) {             /* one that was just found flashes in its colour; all have it once they are apart */
    double fresh = m->region == W.main ? 1 - CLAMP((s->found - m->order - 0.6) / 1.2, 0, 1) : 0;
    return m->region == W.main ? MAX(s->apart, 0.9 * fresh) : 0;
}
/* the peaks: at every plane where a molecule lies the sum of all of them, and of these the highest, as the image is the
   highest of all planes */
static float peaks_at(const Shot *s, double y, double x, float *tint) {
    double k = 1 / (2 * W.land->sigma_yx * W.land->sigma_yx * s->narrow * s->narrow), kz = 1 / (2 * W.land->sigma_z * W.land->sigma_z * s->narrow * s->narrow);
    double far = 9 / k / 2;                                  /* 3 sigma */
    int reach = (int)ceil(sqrt(far)), n = 0;
    float g[MOST], z[MOST];
    const Mol *who[MOST];
    for (int b = MAX((int)floor((y - reach) / CELL), 0); b <= MIN((int)floor((y + reach) / CELL), W.ch - 1); b++) for (int a = MAX((int)floor((x - reach) / CELL), 0); a <= MIN((int)floor((x + reach) / CELL), W.cw - 1); a++)
        for (int i = W.cell[b * W.cw + a]; i >= 0 && n < MOST; i = W.next[i]) {
            const Mol *m = &W.mol[i];
            double d = (m->ay - y) * (m->ay - y) + (m->ax - x) * (m->ax - x);
            if (d > far) continue;
            double w = shows(s, m);
            if (w <= 0) continue;
            g[n] = (float)(w * exp(-d * k)); z[n] = m->z; who[n++] = m;
        }
    tint[0] = tint[1] = tint[2] = tint[3] = 0;
    if (!n) return 0;
    float best = 0, all = 0;
    for (int i = 0; i < n; i++) {
        float sum = 0;
        for (int j = 0; j < n; j++) sum += z[i] == z[j] ? g[j] : g[j] * expf((float)(-(z[i] - z[j]) * (z[i] - z[j]) * kz));
        best = MAX(best, sum);
        if (who[i]->region < 0) continue;
        Color c = HUES[who[i]->order % 8];
        float w = g[i] * g[i]; w *= w * (float)hue(s, who[i]);
        tint[0] += w * (float)(c >> 16 & 255); tint[1] += w * (float)(c >> 8 & 255); tint[2] += w * (float)(c & 255);
        all += w;
        tint[3] = MAX(tint[3], g[i] * (float)hue(s, who[i]));
    }
    if (all > 0) for (int i = 0; i < 3; i++) tint[i] /= all;
    tint[3] = MIN(tint[3] * 1.8f, 1);
    return best;
}
static void heights_row(void *ctx, int r) {
    const Shot *s = ctx;
    float *h = W.height + (size_t)r * (size_t)s->cols, *t = W.tint + (size_t)r * (size_t)s->cols * 4;
    double y = s->y0 + r * s->dy;
    for (int i = 0; i < s->cols; i++, t += 4) {
        double x = s->x0 + i * s->dx;
        float a = land_at(s->lod, y, x);
        if (s->blend > 0 && s->lod + 1 < LEVELS) a += (land_at(s->lod + 1, y, x) - a) * s->blend;
        t[3] = 0;
        if (s->found > 0 || s->grow > 0) {
            float p = peaks_at(s, y, x, t);
            a += (p - a) * (float)s->model;
        }
        h[i] = a;
    }
}
static void verts_row(void *ctx, int r) {
    const Shot *s = ctx;
    const float *h = W.height + (size_t)r * (size_t)s->cols, *up = r ? h - s->cols : h, *dn = r + 1 < s->rows ? h + s->cols : h, *t = W.tint + (size_t)r * (size_t)s->cols * 4;
    Vert *v = W.vert + (size_t)r * (size_t)s->cols;
    float c = (float)cos(s->yaw), n = (float)sin(s->yaw), cp = (float)cos(s->pitch), sp = (float)sin(s->pitch), D = (float)s->dist, U = (float)s->up, lo = 1e9f, hi = -1e9f;
    float Y = (float)((s->y0 + r * s->dy - s->cy) * s->scale), stepx = (float)(s->dx * s->scale), stepy = (float)(s->dy * s->scale);
    float edge_y = (float)MIN(r, s->rows - 1 - r) / (0.12f * (float)s->rows), tilt = (float)s->tilt, wave = (float)(s->scale / (30 * ui_scale));
    for (int i = 0; i < s->cols; i++, t += 4) {
        float X = (float)((s->x0 + i * s->dx - s->cx) * s->scale), e = h[i], H = e * U;
        float a = X * c - Y * n, b = X * n + Y * c, p = D / (D - (b * sp + H * cp));
        v[i].x = (float)s->mx + a * p; v[i].y = (float)s->my + (b * cp - H * sp) * p; v[i].h = e;
        lo = MIN(lo, v[i].y); hi = MAX(hi, v[i].y);
        /* the light comes from the upper left of the canvas, low; a second, weak one from the right gives the shaded sides their form */
        float nx = (h[MAX(i - 1, 0)] - h[MIN(i + 1, s->cols - 1)]) * U / (2 * stepx), ny = (up[i] - dn[i]) * U / (2 * stepy);
        float wx = nx * c - ny * n, wy = nx * n + ny * c, len = 1 / sqrtf(1 + wx * wx + wy * wy);
        float sun = (-0.62f * wx - 0.35f * wy + 0.70f) * len, back = (0.75f * wx + 0.1f * wy + 0.15f) * len;
        sun = MAX(sun, 0); back = MAX(back, 0);
        float light = 1 + tilt * (0.26f + 1.02f * sun - 1), shine = sun * sun; shine *= shine; shine *= shine * tilt * MIN(e, 1.f) * 55;
        /* dark ground, the channel's colour at one mRNA, white-hot above several */
        float q = MIN(e, 1.f), q2 = q * (0.35f + 0.65f * q), w = CLAMP((e - 1.1f) / 3.5f, 0.f, 0.8f);
        float R = 15 + (s->cr - 15) * q2, G = 20 + (s->cg - 20) * q2, B = 31 + (s->cb - 31) * q2;
        R += (255 - R) * w; G += (255 - G) * w; B += (250 - B) * w;
        if (t[3] > 0) { float k = t[3], f = 0.35f + 0.65f * q; R += (t[0] * f - R) * k; G += (t[1] * f - G) * k; B += (t[2] * f - B) * k; }
        float far = MIN(MIN((float)MIN(i, s->cols - 1 - i) / (0.12f * (float)s->cols), edge_y), 1.f);
        far = 1 + (far * far * (3 - 2 * far) - 1) * tilt;
        float cool = back * tilt * 34, wx_ = (float)(s->x0 + i * s->dx) * wave, wy_ = (float)(s->y0 + r * s->dy) * wave, tt = (float)s->time;
        float swell = sinf(wx_ * 1.1f + wy_ * 0.6f + tt * 1.7f) + sinf(wx_ * -0.5f + wy_ * 1.3f - tt * 1.3f) + sinf((wx_ + wy_) * 2.1f + tt * 2.3f) * 0.5f;
        v[i].s = far * (0.92f + 0.05f * swell + MAX(swell - 1.6f, 0) * 0.16f + 0.35f * CLAMP(-b / 900, -0.6f, 1.f));
        v[i].r = 9 + (R * light + shine + cool * 0.35f - 9) * far; v[i].g = 11 + (G * light + shine + cool * 0.7f - 11) * far; v[i].b = 16 + (B * light + shine + cool * 1.2f - 16) * far;
    }
    W.low[r] = lo; W.high[r] = hi;
}
/* one triangle, the part inside the rows y0..y1-1 */
static void triangle(const Shot *s, const Vert *a, const Vert *b, const Vert *c, int y0, int y1) {
    const Vert *t;
    if (b->y < a->y) { t = a; a = b; b = t; }
    if (c->y < a->y) { t = a; a = c; c = t; }
    if (c->y < b->y) { t = b; b = c; c = t; }
    int top = MAX((int)ceilf(a->y - 0.5f), y0), bot = MIN((int)ceilf(c->y - 0.5f), y1);
    if (top >= bot) return;
    float det = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
    if (fabsf(det) < 1e-6f) return;
    float inv = 1 / det;
#define SLOPE(f) float f##x = ((b->f - a->f) * (c->y - a->y) - (c->f - a->f) * (b->y - a->y)) * inv, f##y = ((c->f - a->f) * (b->x - a->x) - (b->f - a->f) * (c->x - a->x)) * inv
    SLOPE(h); SLOPE(r); SLOPE(g); SLOPE(b); SLOPE(s);
#undef SLOPE
    float steep = sqrtf(hx * hx + hy * hy) + 1e-5f, water = (float)s->water, wet = (float)s->watery, fine = s->fine, al = (float)s->alpha;
    float longk = c->y > a->y ? (c->x - a->x) / (c->y - a->y) : 0, k1 = b->y > a->y ? (b->x - a->x) / (b->y - a->y) : 0, k2 = c->y > b->y ? (c->x - b->x) / (c->y - b->y) : 0;
    for (int y = top; y < bot; y++) {
        float py = (float)y + 0.5f, e0 = a->x + (py - a->y) * longk, e1 = py < b->y ? a->x + (py - a->y) * k1 : b->x + (py - b->y) * k2;
        if (e1 < e0) { float q = e0; e0 = e1; e1 = q; }
        int x0 = MAX((int)ceilf(e0 - 0.5f), s->c.x), x1 = MIN((int)ceilf(e1 - 0.5f), s->c.x + s->c.w);
        if (x0 >= x1) continue;
        float ox = (float)x0 + 0.5f - a->x, oy = py - a->y, h = a->h + ox * hx + oy * hy, r = a->r + ox * rx + oy * ry, g = a->g + ox * gx + oy * gy, l = a->b + ox * bx + oy * by, sw = a->s + ox * sx + oy * sy;
        u32 *p = s->px + (size_t)y * (size_t)s->pw + (size_t)x0;
        for (int x = x0; x < x1; x++, p++, h += hx, sw += sx, r += rx, g += gx, l += bx) {
            float R = r, G = g, B = l;
            if (wet > 0) {
                float d = h - water;
                if (d < 0) { float m = wet * (0.66f + MIN(-d * 0.18f, 0.24f)); R += (11 * sw - R) * m; G += (50 * sw - G) * m; B += (86 * sw - B) * m; }
                float shore = 1 - fabsf(d) / (steep * 1.6f + 0.004f);
                if (shore > 0) { shore *= wet; R += (150 - R) * shore; G += (240 - G) * shore; B += (255 - B) * shore; }
            }
            if (fine > 0 && h > 0.3f && steep < 0.16f && h > water) {     /* lines of equal height, every half mRNA */
                float q = h * 2, d = fabsf(q - floorf(q + 0.5f)) / 2, m = 1 - d / (steep * 0.9f);
                if (m > 0) { m *= fine; R += (255 - R) * m; G += (255 - G) * m; B += (255 - B) * m; }
            }
            int ir = (int)R, ig = (int)G, ib = (int)B;
            if (al < 1) { u32 o = *p; float ro = (float)(o >> 16 & 255), go = (float)(o >> 8 & 255), bo = (float)(o & 255); ir = (int)(ro + ((float)MIN(ir, 255) - ro) * al); ig = (int)(go + ((float)MIN(ig, 255) - go) * al); ib = (int)(bo + ((float)MIN(ib, 255) - bo) * al); }
            *p = (u32)CLAMP(ir, 0, 255) << 16 | (u32)CLAMP(ig, 0, 255) << 8 | (u32)CLAMP(ib, 0, 255);
        }
    }
}
/* the squares of the grid from far to near, so that what is in front covers what is behind: from the borders to the point under the eye */
static void band_draw(void *ctx, int part) {
    const Shot *s = ctx;
    int y0 = s->c.y + part * BAND, y1 = MIN(y0 + BAND, s->c.y + s->c.h);
    float f0 = (float)y0, f1 = (float)y1, left = (float)s->c.x, right = (float)(s->c.x + s->c.w);
    for (int i = 0; i < s->rows - 1; i++) {
        int r = i < s->camr ? i : s->rows - 2 - (i - s->camr);
        if (MIN(W.low[r], W.low[r + 1]) > f1 || MAX(W.high[r], W.high[r + 1]) < f0) continue;
        const Vert *a = W.vert + (size_t)r * (size_t)s->cols, *b = a + s->cols;
        for (int j = 0; j < s->cols - 1; j++) {
            int c = j < s->camc ? j : s->cols - 2 - (j - s->camc);
            const Vert *p = a + c, *q = b + c;
            float lo = MIN(MIN(p[0].y, p[1].y), MIN(q[0].y, q[1].y)), hi = MAX(MAX(p[0].y, p[1].y), MAX(q[0].y, q[1].y));
            if (lo >= f1 || hi < f0) continue;
            if (MAX(MAX(p[0].x, p[1].x), MAX(q[0].x, q[1].x)) < left || MIN(MIN(p[0].x, p[1].x), MIN(q[0].x, q[1].x)) > right) continue;
            triangle(s, p, p + 1, q, y0, y1);
            triangle(s, p + 1, q + 1, q, y0, y1);
        }
    }
}
static double ramp(double t, double from, double len) { double u = CLAMP((t - from) / len, 0, 1); return u * u * u * (u * (6 * u - 15) + 10); }
static double mixed(double a, double b, double t) { return a + (b - a) * t; }
static void say(Rect r, const char *text, double alpha) {
    if (alpha <= 0) return;
    int w = MIN(text_width(text, FONT_NORMAL) + S(28), r.w - S(24));
    Rect p = rect(r.x + S(12), r.y + r.h - S(42), w, S(30));
    draw_round(p, S(15), color_alpha(0xe8181b21, alpha));
    draw_text_in(rect(p.x + S(14), p.y, p.w - S(20), p.h), text, FONT_NORMAL, color_alpha(T.text, alpha), ALIGN_LEFT);
}
static void bead(double x, double y, double rad, Color c, double a) {
    draw_disc(x, y, rad + 1.2 * ui_scale, color_alpha(0xff0b0d12, 0.75 * a));
    draw_disc(x, y, rad, color_alpha(c, a));
    draw_disc(x - rad * 0.3, y - rad * 0.32, rad * 0.34, color_alpha(0xffffffff, 0.8 * a));
}
bool land_draw(Viewer *v, Rect r) {
    if (!W.land) return false;
    double t = ui_time();
    if (W.as != v->emptied || !ui_motion) { land_end(); return false; }
    int ready = __atomic_load_n(&W.land->ready, __ATOMIC_ACQUIRE);
    if (!ready) { ui_ticking(); return true; }
    if (!W.start) {
        W.start = t;
        if (ready != 1 || W.land->h < 8 || W.land->w < 8 || !make_levels()) { land_end(); return false; }
        W.cy = v->oy + (r.h / 2.0) / v->zoom - 0.5 - W.oy; W.cx = v->ox + (r.w / 2.0) / v->zoom - 0.5 - W.ox;
        double hy = r.h / 2.0 / v->zoom, hx = r.w / 2.0 / v->zoom, best = -1;
        for (int k = 0; k < W.regs; k++) {                  /* the one to look at: in view, not at the border, with many molecules */
            const Reg *g = &W.reg[k];
            bool in = fabs(g->y - W.cy) < hy && fabs(g->x - W.cx) < hx, border = MIN(MIN(g->y, g->x), MIN(W.land->h - g->y, W.land->w - g->x)) < 12;
            double worth = MIN(g->n, 24) + (in ? 1000 : 0) - (border ? 6 : 0) - (g->n < 2 ? 100 : 0);
            if (worth > best || W.main < 0) { best = worth; W.main = k; }
        }
        for (int k = 0; k < W.regs; k++) for (int i = 0; i < W.reg[k].n; i++) W.reg[k].top = MAX(W.reg[k].top, land_at(0, W.mol[W.reg[k].first + i].y, W.mol[W.reg[k].first + i].x));
        if (W.main >= 0) {
            const Reg *g = &W.reg[W.main];
            for (int i = 0; i < g->n; i++) W.main_top = MAX(W.main_top, land_at(0, W.mol[g->first + i].y, W.mol[g->first + i].x));
        }
    }
    if (!W.end_at && t > W.start + 0.25 && (ui_mouse_pressed(0) || ui_mouse_pressed(1) || ui_mouse_pressed(2) || ui_wheel() != 0)) W.end_at = t;
    t -= W.start;
    /* the clock */
    const Reg *g = W.main >= 0 ? &W.reg[W.main] : NULL;
    double fly = 1.55, arrive = fly + 0.85, count = g ? CLAMP(0.13 * g->n, 0.45, 1.3) : 0, split = arrive + count + 0.2, open = split + 1.0;
    double back = g ? open + 0.65 : 1.9, over = back + 0.9;
    double leave = W.end_at ? CLAMP((W.start + t - W.end_at) / 0.15, 0, 1) : CLAMP((t - over) / 0.3, 0, 1);
    if (leave >= 1) { land_end(); return false; }
    ui_moving();
    viewer_covered = true;

    Shot s = {0};
    int pw;
    s.px = ui_pixels(&pw); s.pw = pw; s.c = rect_and(r, clip_now());
    if (s.c.w <= 0 || s.c.h <= 0) return true;
    double home = ramp(t, back, 0.9), tilt = ramp(t, 0.1, 0.85) * (1 - home), near = g ? ramp(t, fly, 0.85) * (1 - home) : 0;
    s.tilt = tilt;
    s.alpha = MIN(CLAMP(t / 0.2, 0, 1), 1 - leave);
    s.pitch = tilt * mixed(0.98, 1.0, near);
    s.yaw = tilt * (0.30 - 0.11 * t);                        /* it turns slowly all the time */
    s.mx = r.x + r.w / 2.0; s.my = r.y + r.h / 2.0 + tilt * near * 0.13 * r.h;
    s.dist = 1.7 * MAX(r.w, r.h);
    double wide = v->zoom, close = g ? MIN(r.w, r.h) / MAX(30.0, 2 * g->reach + 24 + 2.2 * W.land->sigma_yx * sqrt(g->n)) : wide;
    close = MAX(close, wide);
    s.scale = exp(mixed(log(wide), log(close), near));
    /* the middle goes there while the scale grows: seen from the end of the way both arrive together */
    double way = close > wide * 1.001 ? (1 / wide - 1 / s.scale) / (1 / wide - 1 / close) : near;
    s.cy = g ? mixed(W.cy, g->y, way) : W.cy; s.cx = g ? mixed(W.cx, g->x, way) : W.cx;
    double low = 36 * ui_scale * CLAMP(wide / 1.2, 0.5, 2), tall = mixed(0.40 * r.h / MAX(W.main_top, 2), 0.17 * r.h, g ? ramp(t, split, 0.9) : 0);
    s.up = tilt * exp(mixed(log(low), log(tall), near));
    double drain = g ? ramp(t, split, 0.75) : 0;
    s.watery = ramp(t, 0.75, 0.3) * (1 - home);
    s.water = ramp(t, 0.75, 0.65) * mixed(W.land->level, 0.32, drain);
    s.found = g ? MAX((t - arrive) / count, 0) * g->n : 0;    /* it runs on, so that the last one also gets its time */
    s.grow = g ? ramp(t, split, 0.6) : 0;
    s.model = g ? ramp(t, split - 0.1, 0.55) : 0;
    s.time = t;
    s.apart = g ? ramp(t, split + 0.05, 0.9) * (1 - ramp(t, back, 0.6)) : 0;
    place(s.apart);
    s.narrow = 1 - 0.42 * (g ? ramp(t, split + 0.25, 0.75) : 0);
    s.fine = (float)(0.20 * near);
    s.cr = (float)(W.color >> 16 & 255) * 0.86f + 12; s.cg = (float)(W.color >> 8 & 255) * 0.86f + 12; s.cb = (float)(W.color & 255) * 0.86f + 12;

    /* the grid: a little more than what is in view */
    double more = 1 + 0.75 * tilt, hw = r.w / 2.0 / s.scale * more, hh = r.h / 2.0 / s.scale * more, pixel = mixed(3.2, 4.4, near) * ui_scale;
    double x0 = s.cx - hw, x1 = s.cx + hw, y0 = s.cy - hh, y1 = s.cy + hh;
    if (near <= 0) { x0 = MAX(x0, -0.5); y0 = MAX(y0, -0.5); x1 = MIN(x1, W.land->w - 0.5); y1 = MIN(y1, W.land->h - 0.5); }
    else {                                                  /* the borders of the image hold the grid */
        x0 = CLAMP(x0, -0.5, W.land->w - 0.5); x1 = CLAMP(x1, -0.5, W.land->w - 0.5); y0 = CLAMP(y0, -0.5, W.land->h - 0.5); y1 = CLAMP(y1, -0.5, W.land->h - 0.5);
    }
    if (x1 - x0 < 1 || y1 - y0 < 1) { land_end(); return false; }
    s.cols = CLAMP((int)((x1 - x0) * s.scale / pixel), 8, 700); s.rows = CLAMP((int)((y1 - y0) * s.scale / pixel), 8, 500);
    s.x0 = x0; s.y0 = y0; s.dx = (x1 - x0) / (s.cols - 1); s.dy = (y1 - y0) / (s.rows - 1);
    double l = CLAMP(log2(MAX(MAX(s.dx, s.dy), 1)), 0, LEVELS - 1);
    s.lod = (int)l; s.blend = (float)(l - s.lod);
    size_t room = (size_t)s.rows * (size_t)s.cols;
    if (room > W.room) {
        free(W.height); free(W.tint); free(W.vert);
        W.room = room + room / 4;
        W.height = malloc(W.room * sizeof(float)); W.tint = malloc(W.room * 4 * sizeof(float)); W.vert = malloc(W.room * sizeof(Vert));
    }
    if (!W.low) { W.low = malloc(501 * sizeof(float)); W.high = malloc(501 * sizeof(float)); }
    if (!W.height || !W.tint || !W.vert || !W.low || !W.high) { land_end(); return false; }
    double ex = s.dist * sin(s.pitch) * sin(s.yaw), ey = s.dist * sin(s.pitch) * cos(s.yaw);      /* the ground below the eye */
    s.camc = CLAMP((int)((s.cx + ex / s.scale - s.x0) / s.dx), 0, s.cols - 1); s.camr = CLAMP((int)((s.cy + ey / s.scale - s.y0) / s.dy), 0, s.rows - 1);

    draw_rect(r, color_alpha(0xff090b10, s.alpha));
    s.px = ui_pixels(&pw);
    parallel_draw(s.rows, heights_row, &s);
    parallel_draw(s.rows, verts_row, &s);
    parallel_draw((s.c.h + BAND - 1) / BAND, band_draw, &s);

    /* a beam of light over every region that stands out of the water */
    double beam = ramp(t, 1.0, 0.4) * (1 - ramp(t, fly + 0.2, 0.5));
    if (g && beam > 0) for (int k = 0; k < MIN(W.regs, 200); k++) {
        double x, y, w = 1.3 * ui_scale, tall_ = S(74) * beam;
        spot_on(&s, W.reg[k].y, W.reg[k].x, W.reg[k].top, &x, &y);
        for (int i = 0; i < 14; i++) {
            double a = beam * (1 - i / 14.0);
            draw_rect(rect((int)(x - 4 * w), (int)(y - tall_ * (i + 1) / 14), (int)(8 * w), (int)(tall_ / 14) + 1), color_alpha(0xff48d8ff, 0.10 * a * a));
            draw_line(x, y - tall_ * i / 14, x, y - tall_ * (i + 1) / 14, 1.6 * w, color_alpha(0xffa8f0ff, 0.85 * a * a));
        }
    }

    /* the molecules, on a stem above their peak; two on the same spot of the image one above the other */
    double shown = 1 - leave;
    if (g) {
        double lift = 15 * ui_scale;
        int drawn = 0;
        for (int i = W.reg[0].first; i < W.n && drawn < 6000; i++) {
            const Mol *m = &W.mol[i];
            double here = m->region == W.main ? CLAMP((s.found - m->order) / 1.6, 0, 1) : ramp(t, back, 0.3);
            if (here <= 0) continue;
            int below = 0;
            for (int j = W.reg[m->region].first; j < i; j++) if (fabsf(W.mol[j].y - m->y) < 1.5f && fabsf(W.mol[j].x - m->x) < 1.5f) below++;
            double stack = below * (1 - s.apart);
            double ground = land_at(0, m->ay, m->ax), x, y, px_, py;
            float tint[4];
            if (s.model > 0) ground += (peaks_at(&s, m->ay, m->ax, tint) - ground) * s.model;
            ground = MAX(ground, s.watery > 0 ? s.water : 0);
            spot_on(&s, m->ay, m->ax, ground, &px_, &py);
            if (px_ < r.x - S(20) || px_ > r.x + r.w + S(20) || py < r.y - S(20) || py > r.y + r.h + S(40)) continue;
            double up = lift * (1 + 0.85 * stack) * tilt * near, fall = (1 - ui_smooth(here)) * 46 * ui_scale * tilt * near;
            x = px_; y = py - up - fall;
            Color c = HUES[m->order % 8];
            if (up > 2) draw_line(px_, py, x, y, 1.3 * ui_scale, color_alpha(c, 0.75 * here * shown));
            bead(x, y, mixed(2.6, 5.0, near) * ui_scale, c, here * shown);
            drawn++;
        }
        /* how many are in each region, while the view goes back */
        double tell = MIN(ramp(t, back + 0.15, 0.35), 1) * shown;
        if (tell > 0 && W.regs <= 60) for (int k = 0; k < W.regs; k++) {
            double x, y;
            char many[16];
            spot_on(&s, W.reg[k].y, W.reg[k].x, 0, &x, &y);
            if (x < r.x || x > r.x + r.w - S(24) || y < r.y + S(20) || y > r.y + r.h) continue;
            snprintf(many, sizeof many, "%d", W.reg[k].n);
            draw_text((int)x + S(9) + 1, (int)y - S(21) + 1, many, FONT_NORMAL, color_alpha(0xff000000, 0.8 * tell));
            draw_text((int)x + S(9), (int)y - S(21), many, FONT_NORMAL, color_alpha(0xffffffff, tell));
        }
    }
    char text[200];
    if (!W.regs) snprintf(text, sizeof text, t < 0.75 ? "Brightness becomes height" : "Water at %.1f mRNAs: no dense region stands out of it", W.land->level);
    else if (t < 0.75) snprintf(text, sizeof text, "Brightness becomes height");
    else if (t < fly + 0.45) snprintf(text, sizeof text, "Water at the brightness of %.1f mRNAs: %d dense region%s stand%s out", W.land->level, W.regs, W.regs == 1 ? "" : "s", W.regs == 1 ? "s" : "");
    else if (t < split) snprintf(text, sizeof text, "%d mRNA%s found in this mountain", CLAMP((int)s.found, 1, g->n), MIN((int)s.found, g->n) <= 1 ? "" : "s");
    else if (t < back) snprintf(text, sizeof text, "Pulled apart, valleys open between them: %d single mRNA%s", g->n, g->n == 1 ? "" : "s");
    else { int all = 0; for (int k = 0; k < W.regs; k++) all += W.reg[k].n; snprintf(text, sizeof text, "%d dense region%s: %d mRNAs", W.regs, W.regs == 1 ? "" : "s", all); }
    say(r, text, shown * CLAMP(t / 0.2, 0, 1));
    return true;
}
