/* land.c - Spot tuning, Decompose: how the dense regions were taken apart. Everything drawn is of the calculation: the denoised
   pixels, the gaussian of one mRNA that was fitted, the places where the mRNAs were found and their order. The lines are the
   brightness along the straight line that lies closest to the mRNAs of the region: grey the pixels, in colour the fit with 1, 2, 3 .. mRNAs, which
   is the background and the sum of their gaussians. Both are the brightest of all planes, as in the image. Dashed: the average spot of
   the image, the measured one to which the gaussian was fitted, on the same scales; it stands under every clear peak of the grey line
   (find_peaks) to compare them, not because one was found there.
   Made for the eye are the pace and the smooth line between two pixels (it goes through the pixels). The result is in the
   layer list before this begins; a click or the wheel ends it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "land.h"
#include "stage.h"

typedef struct { int z, y, x; } Mol;                         /* pixels of the land, in the order in which they were found */
typedef struct { int first, n; double y, x, reach; } Reg;
enum { STEPS = 32, CARDS = 4 };
typedef struct {
    int reg;                       /* the region it is about */
    double y, x, dy, dx;           /* the line: a point of it, in these pixels, and its direction */
    int h, w, steps;               /* its pixels, and how many pictures there are of the fit */
    float *pixels, *fit;           /* fit: with 0, 1, .. steps mRNAs found; one mRNA = 1 */
    Rect at;                       /* on the canvas, counted from its corner */
} Card;
static struct {
    EngineLand *land;
    Color color;
    long as;
    int oy, ox;
    double start, end_at;
    Mol *mol; int n;
    Reg *reg; int regs;
    Card card[CARDS]; int cards;
    float top;                     /* the brightest pixel of all cards: they share one scale */
    float *spot;                   /* the average spot, one mRNA = 1 */
} W;

void land_end(void) {
    if (!W.land) return;
    engine_land_release(W.land);
    free(W.mol); free(W.reg); free(W.spot);
    for (int i = 0; i < CARDS; i++) { free(W.card[i].pixels); free(W.card[i].fit); }
    memset(&W, 0, sizeof W);
}
void land_show(EngineLand *land, Table spots, Table regions, int oy, int ox, Color c) {
    stage_end();
    land_end();
    int inside = 0;
    for (int k = 0; k < regions.n; k++) inside += (int)regions.v[(size_t)k * (size_t)regions.cols + 3];
    W.land = land;
    W.mol = calloc((size_t)inside + 1, sizeof *W.mol);
    W.reg = calloc((size_t)regions.n + 1, sizeof *W.reg);
    if (!W.mol || !W.reg || inside > spots.n || land->n != regions.n) { land_end(); return; }
    const i64 *p = spots.v + (size_t)(spots.n - inside) * (size_t)spots.cols;
    W.n = inside; W.regs = regions.n;
    for (int k = 0, first = 0; k < regions.n; k++) {
        Reg *g = &W.reg[k];
        g->first = first; g->n = (int)regions.v[(size_t)k * (size_t)regions.cols + 3];
        int y0 = 1 << 30, x0 = 1 << 30, y1 = 0, x1 = 0;
        for (int i = 0; i < g->n; i++, p += spots.cols) {
            Mol m = { (int)p[0], (int)p[1] - oy, (int)p[2] - ox };
            W.mol[first + i] = m;
            y0 = MIN(y0, m.y); y1 = MAX(y1, m.y); x0 = MIN(x0, m.x); x1 = MAX(x1, m.x);
        }
        g->y = (y0 + y1) / 2.0; g->x = (x0 + x1) / 2.0; g->reach = MAX(y1 - y0, x1 - x0) / 2.0;
        first += g->n;
    }
    W.oy = oy; W.ox = ox; W.color = c; W.as = A.viewer->emptied;
    viewer_over = stage_draw;
}
/* the gaussian over one voxel at a whole number of voxels from its middle, as precompute_erf of the calculation (spots.c) */
static double over_voxel(int k, double voxel, double sigma) {
    double d = floor(abs(k) * voxel), f = 1 / (sqrt(2.0) * sigma);
    return sigma * sqrt(M_PI / 2) * (erf((d + voxel / 2) * f) - erf((d - voxel / 2) * f));
}
static bool make_maps(Card *o) {
    const EngineLand *k = W.land;
    const EngineCut *c = &k->cut[o->reg];
    const Reg *g = &W.reg[o->reg];
    if (!c->v) return false;
    size_t plane = (size_t)c->h * (size_t)c->w, n = plane * (size_t)c->d;
    o->h = c->h; o->w = c->w; o->steps = MIN(g->n, STEPS);
    float *sum = calloc(n, sizeof *sum);
    o->pixels = calloc(plane, sizeof(float)); o->fit = calloc(plane * (size_t)(o->steps + 1), sizeof(float));
    if (!sum || !o->pixels || !o->fit) { free(sum); return false; }
    double one = k->amplitude + k->background, f = k->amplitude / (k->voxel_z * k->voxel_yx * k->voxel_yx);
    for (int s = 0; s <= o->steps; s++) {                    /* (with more mRNAs than pictures several come at once) */
        for (int i = s ? (int)((i64)g->n * (s - 1) / o->steps) : 0; i < (int)((i64)g->n * s / o->steps); i++) {
            const Mol *m = &W.mol[g->first + i];
            float *v = sum;
            for (int z = 0; z < c->d; z++) {
                double a = f * over_voxel(c->z0 + z - m->z, k->voxel_z, k->sigma_z);
                for (int y = 0; y < c->h; y++) {
                    double b = a * over_voxel(c->y0 + y - m->y, k->voxel_yx, k->sigma_yx);
                    for (int x = 0; x < c->w; x++) *v++ += (float)(b * over_voxel(c->x0 + x - m->x, k->voxel_yx, k->sigma_yx));
                }
            }
        }
        float *fit = o->fit + (size_t)s * plane, back = s ? (float)k->background : 0;
        for (size_t i = 0; i < plane; i++) {
            float a = 0;
            for (int z = 0; z < c->d; z++) a = MAX(a, back + sum[(size_t)z * plane + i]);
            fit[i] = (float)(a / one);
        }
    }
    free(sum);
    /* the line that lies closest to all its mRNAs */
    double my = 0, mx = 0, yy = 0, xx = 0, yx = 0;
    for (int i = 0; i < g->n; i++) { my += W.mol[g->first + i].y; mx += W.mol[g->first + i].x; }
    my /= g->n; mx /= g->n;
    for (int i = 0; i < g->n; i++) { double a = W.mol[g->first + i].y - my, b = W.mol[g->first + i].x - mx; yy += a * a; xx += b * b; yx += a * b; }
    double turn = yy + xx > 0 ? 0.5 * atan2(2 * yx, xx - yy) : 0;
    o->y = my - c->y0; o->x = mx - c->x0; o->dy = sin(turn); o->dx = cos(turn);
    for (size_t i = 0; i < plane; i++) {
        u16 a = 0;
        for (int z = 0; z < c->d; z++) a = MAX(a, c->v[(size_t)z * plane + i]);
        o->pixels[i] = (float)(a / one);
        W.top = MAX(W.top, o->pixels[i]);
    }
    return true;
}
static inline void curve(float t, float *w) {               /* Catmull-Rom: smooth, and right on every pixel */
    w[0] = ((-t + 2) * t - 1) * t / 2; w[1] = ((3 * t - 5) * t * t + 2) / 2; w[2] = ((-3 * t + 4) * t + 1) * t / 2; w[3] = (t - 1) * t * t / 2;
}
/* a picture at a point between its pixels */
static float height_in(const float *m, int h, int w, double y, double x) {
    int iy = (int)floor(y), ix = (int)floor(x);
    float a[4], b[4], s = 0;
    curve((float)(y - iy), a); curve((float)(x - ix), b);
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) s += a[j] * b[i] * m[(size_t)CLAMP(iy + j - 1, 0, h - 1) * (size_t)w + (size_t)CLAMP(ix + i - 1, 0, w - 1)];
    return MAX(s, 0);
}
static float height_at(const Card *o, const float *m, double y, double x) { return height_in(m, o->h, o->w, y, x); }
static double ramp(double t, double from, double len) { return ui_smooth(CLAMP((t - from) / len, 0, 1)); }
static void ring(double x, double y, double rad, double thick, Color c) {
    int n = CLAMP((int)rad, 16, 90);
    for (int i = 0; i < n; i++) draw_line(x + rad * cos(2 * M_PI * i / n), y + rad * sin(2 * M_PI * i / n), x + rad * cos(2 * M_PI * (i + 1) / n), y + rad * sin(2 * M_PI * (i + 1) / n), thick, c);
}

/* ---- which regions, and where their cards stand ---- */
static double shared(Rect a, Rect b) { Rect c = rect_and(a, b); return c.w > 0 && c.h > 0 ? (double)c.w * c.h : 0; }
static int half_of(const Reg *g) { return (int)ceil(g->reach) + 7; }                      /* pixels that are shown to each side */
static void middle_of(const Viewer *v, const Reg *g, double *x, double *y) { *x = (g->x + W.ox + 0.5 - v->ox) * v->zoom; *y = (g->y + W.oy + 0.5 - v->oy) * v->zoom; }
static double mark_of(const Viewer *v, const Reg *g) { return MAX(half_of(g) * v->zoom, 9 * ui_scale); }
static Rect mark_box(const Viewer *v, const Reg *g) {
    double x, y, m = mark_of(v, g);
    middle_of(v, g, &x, &y);
    return rect((int)(x - m), (int)(y - m), (int)(2 * m) + 1, (int)(2 * m) + 1);
}
/* beside the region, where it covers no other card and no region of a card; false: there is no such place */
static bool find_place(const Viewer *v, Rect r, Card *o, int before, const int *chosen, int n) {
    static const signed char side[8][2] = { {1, 0}, {-1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, -1}, {1, 1}, {-1, 1} };
    const Reg *g = &W.reg[o->reg];
    double x, y, m = mark_of(v, g) + S(26);
    middle_of(v, g, &x, &y);
    for (int i = 0; i < 8; i++) {
        Rect c = rect((int)(side[i][0] ? side[i][0] > 0 ? x + m : x - m - o->at.w : x - o->at.w / 2.0), (int)(side[i][1] ? side[i][1] > 0 ? y + m : y - m - o->at.h : y - o->at.h / 2.0), o->at.w, o->at.h);
        if (side[i][0]) c.y = CLAMP(c.y, S(12), r.h - c.h - S(12)); else c.x = CLAMP(c.x, S(12), r.w - c.w - S(12));
        if (c.x < S(12) || c.y < S(12) || c.x + c.w > r.w - S(12) || c.y + c.h > r.h - S(12)) continue;
        bool free_ = true;
        Rect wide = rect(c.x - S(8), c.y - S(8), c.w + S(16), c.h + S(16));
        for (int k = 0; k < before && free_; k++) free_ = shared(wide, W.card[k].at) == 0;
        for (int k = 0; k < n && free_; k++) free_ = shared(c, mark_box(v, &W.reg[chosen[k]])) == 0;
        if (free_) { o->at = c; return true; }
    }
    return false;
}
static void choose(const Viewer *v, Rect r) {
    int order[24], n = 0, w = S(196), h = S(122), most = CLAMP((int)(0.2 * r.w * r.h / ((double)w * h)), 1, CARDS);       /* four fifths of the canvas stay free */
    for (int k = 0; k < W.regs; k++) {                      /* the regions in view, the most mRNAs first */
        double x, y;
        middle_of(v, &W.reg[k], &x, &y);
        if (x < 0 || y < 0 || x >= r.w || y >= r.h) continue;
        int i = n < 24 ? n++ : 24;
        for (; i > 0 && W.reg[order[i - 1]].n < W.reg[k].n; i--) if (i < 24) order[i] = order[i - 1];
        if (i < 24) order[i] = k;
    }
    int chosen[CARDS];
    for (int i = 0; i < n && W.cards < most; i++) {
        const Reg *g = &W.reg[order[i]];
        double x, y, a, b;
        bool close = false;                                   /* one of every group of regions, so that the rings stay apart */
        middle_of(v, g, &x, &y);
        for (int k = 0; k < W.cards; k++) {
            middle_of(v, &W.reg[chosen[k]], &a, &b);
            close |= hypot(a - x, b - y) < mark_of(v, g) + mark_of(v, &W.reg[chosen[k]]) + S(6) || shared(mark_box(v, g), W.card[k].at) > 0;
        }
        if (close) continue;
        Card *o = &W.card[W.cards];
        *o = (Card){ .reg = order[i], .at = rect(0, 0, w, h) };
        if (!find_place(v, r, o, W.cards, chosen, W.cards)) {
            if (W.cards || i + 1 < n) continue;
            o->at = rect((r.w - w) / 2, MAX(r.h - h - S(12), 0), w, h);      /* a small window or a large region: over it, but there */
        }
        if (!make_maps(o)) { free(o->pixels); free(o->fit); memset(o, 0, sizeof *o); continue; }
        chosen[W.cards++] = order[i];
    }
}

/* apart from the grey line and from the colour of the channel */
static Color spot_color(void) {
    int r = W.color >> 16 & 255, g = W.color >> 8 & 255, b = W.color & 255;
    return r > 150 && g > 90 && b < 150 ? 0xff8fc4ff : 0xffffc466;
}
/* The peaks of the grey line, in steps of 1/FINE pixel from its left end: the highest point, and every other one with a valley
   (at least 0.05 mRNA deep) before the next higher one and an mRNA of the fit within 1.5 pixels along the line. */
enum { FINE = 8, PEAKS = 6 };
static int find_peaks(const Card *o, int half, int *peak) {
    int n = 2 * half * FINE + 1, found = 0, best = -1;
    float *h = malloc((size_t)n * sizeof *h);
    if (!h) return 0;
    for (int i = 0; i < n; i++) {
        double q = (double)i / FINE - half, py = o->y + q * o->dy, px = o->x + q * o->dx;
        h[i] = px < 0 || py < 0 || px > o->w - 1 || py > o->h - 1 ? -1 : height_at(o, o->pixels, py, px);
        if (h[i] >= 0 && (best < 0 || h[i] > h[best])) best = i;
    }
    if (best >= 0) peak[found++] = best;
    const Reg *g = &W.reg[o->reg];
    const EngineCut *cut = &W.land->cut[o->reg];
    for (int i = 1; i + 1 < n && found < PEAKS; i++) {
        if (i == best || h[i - 1] < 0 || h[i + 1] < 0 || h[i] <= h[i - 1] || h[i] < h[i + 1]) continue;
        float low[2] = { h[i], h[i] };
        bool higher[2] = { false, false };
        for (int e = 0; e < 2; e++) for (int k = i; k >= 0 && k < n && h[k] >= 0; k += e ? 1 : -1) {
            if (h[k] > h[i]) { higher[e] = true; break; }
            low[e] = MIN(low[e], h[k]);
        }
        float valley = higher[0] && higher[1] ? MAX(low[0], low[1]) : higher[0] ? low[0] : low[1];
        if (h[i] - valley < 0.05f) continue;
        bool fitted = false;
        for (int k = 0; k < g->n && !fitted; k++) {
            const Mol *m = &W.mol[g->first + k];
            double q = (m->y - cut->y0 - o->y) * o->dy + (m->x - cut->x0 - o->x) * o->dx;
            fitted = fabs(q - ((double)i / FINE - half)) <= 1.5;
        }
        if (fitted) peak[found++] = i;
    }
    free(h);
    return found;
}
static void card_draw(const Viewer *v, Rect r, const Card *o, double at, double first, double pace, double alpha) {
    const Reg *g = &W.reg[o->reg];
    double done = CLAMP((at - first) / (pace * g->n), 0, 1), step = done * o->steps, rx, ry, mark = mark_of(v, g);
    int half = half_of(g), cw = o->at.w, ch = o->at.h;
    middle_of(v, g, &rx, &ry);
    rx += r.x; ry += r.y;
    Rect card = rect(r.x + o->at.x, r.y + o->at.y, cw, ch);
    double tx = CLAMP(rx, card.x + S(10), card.x + cw - S(10)), ty = CLAMP(ry, card.y + S(10), card.y + ch - S(10)), d = hypot(tx - rx, ty - ry);
    if (card.x > rx) tx = card.x; else if (card.x + cw < rx) tx = card.x + cw; else ty = card.y > ry ? card.y : card.y + ch;
    d = hypot(tx - rx, ty - ry);
    if (d > mark) draw_line(rx + (tx - rx) / d * mark, ry + (ty - ry) / d * mark, tx, ty, 1.2 * ui_scale, color_alpha(0xffffffff, 0.45 * alpha));
    ring(rx, ry, mark, 1.2 * ui_scale, color_alpha(0xffffffff, 0.6 * alpha));
    const EngineCut *cut = &W.land->cut[o->reg];
    double lx = rx + (o->x + cut->x0 - g->x) * v->zoom, ly = ry + (o->y + cut->y0 - g->y) * v->zoom, from = MAX(mark * 0.55, half * v->zoom * 0.6);      /* where the line lies, left open in the middle */
    for (int e = -1; e <= 1; e += 2) draw_line(lx + e * from * o->dx, ly + e * from * o->dy, lx + e * mark * o->dx, ly + e * mark * o->dy, 1.4 * ui_scale, color_alpha(0xffffffff, 0.8 * alpha));
    const Color paper = 0xff1b1e24;
    draw_round(card, S(9), color_alpha(paper, alpha));

    /* along the line through the region: the pixels are one grey line, and every mRNA found adds a curve, the fit with it and
       all before it, so that they fill the space below the line as far as the fit explains it */
    double left = card.x + S(66), wd = cw - S(78), base = card.y + ch - S(11);
    int s0 = CLAMP((int)step, 0, o->steps), s1 = MIN(s0 + 1, o->steps);
    size_t plane = (size_t)o->h * (size_t)o->w;
    double up = ramp(at, 0.1, 0.5) * 0.66 * ch / MAX(W.top, 1.5), come = ramp(step - s0, 0, 0.7);
    Color fit = color_mix(W.color, 0xffffffff, 0.15);
    draw_rect(rect((int)left, (int)base, (int)wd + 1, MAX(S(1), 1)), color_alpha(0xff3a404b, alpha));
    for (int s = 1; s <= s0 + (s1 > s0 && come > 0) + 1; s++) {
        bool grey = s == s0 + (s1 > s0 && come > 0) + 1, coming = s > s0, on = false;      /* the grey line last, on top */
        double before = 0;
        for (int x = 0; x <= (int)wd; x++) {
            double q = (x / wd * 2 - 1) * half, py = o->y + q * o->dy, px = o->x + q * o->dx;
            if (px < 0 || py < 0 || px > o->w - 1 || py > o->h - 1) { on = false; continue; }      /* past the border of the image there is nothing to show */
            double h;
            if (grey) h = height_at(o, o->pixels, py, px);
            else {
                h = height_at(o, o->fit + (size_t)s * plane, py, px);
                double lower = height_at(o, o->fit + (size_t)(s - 1) * plane, py, px);
                if (coming) h = lower + (h - lower) * come;
                double y0 = base - h * up, y1 = base - lower * up;
                if (y1 - y0 > 0.5) draw_rect(rect((int)left + x, (int)y0, 1, (int)y1 - (int)y0), color_alpha(fit, alpha * (s % 2 ? 0.24 : 0.17)));
            }
            double y = base - h * up;
            if (on) draw_line(left + x - 1, before, left + x, y, (grey ? 1.7 : 1.2) * ui_scale, grey ? color_alpha(0xffc4cad4, alpha) : color_alpha(fit, alpha * (coming ? come : 1)));
            before = y; on = true;
        }
    }
    if (W.spot) {
        int sh = W.land->spot_h, sw = W.land->spot_w, peak[PEAKS], peaks = find_peaks(o, half, peak);
        double my = (sh - 1) / 2.0, mx = (sw - 1) / 2.0, high = 0;
        Color c = color_alpha(spot_color(), alpha);
        for (int k = 0; k < peaks; k++) {
            double under = (double)peak[k] / FINE / (2 * half) * wd, before = 0, way = 0;
            bool on = false;
            for (int x = 0; x <= (int)wd; x++) {
                double q = (x - under) / wd * 2 * half, py = my + q * o->dy, px = mx + q * o->dx;
                if (px < 0 || py < 0 || px > sw - 1 || py > sh - 1) { on = false; continue; }
                double h = height_in(W.spot, sh, sw, py, px), y = base - h * up;
                high = MAX(high, h);
                if (on) {
                    if (fmod(way, 6 * ui_scale) < 3.8 * ui_scale) draw_line(left + x - 1, before, left + x, y, 1.6 * ui_scale, c);
                    way += hypot(1, y - before);
                }
                before = y; on = true;
            }
        }
        int ty_ = (int)MIN(base - high * up / 2 - S(14), base - S(27));
        draw_text(card.x + S(10), ty_, "average", FONT_SMALL, c);
        draw_text(card.x + S(10), ty_ + S(13), "spot", FONT_SMALL, c);
    }
    char text[80];
    int now_ = CLAMP((int)(done * g->n + 0.3), 0, g->n);
    if (now_) snprintf(text, sizeof text, "fitted with %d mRNA%s", now_, now_ == 1 ? "" : "s"); else snprintf(text, sizeof text, "measured (denoised)");
    draw_text_in(rect(card.x + S(10), card.y + S(6), cw - S(20), S(18)), text, FONT_SMALL, color_alpha(T.text, alpha), ALIGN_LEFT);
}
void land_draw(Viewer *v, Rect r) {
    if (!W.land) return;
    double t = ui_time();
    if (W.as != v->emptied || !ui_motion) { land_end(); return; }
    if (!__atomic_load_n(&W.land->ready, __ATOMIC_ACQUIRE)) { ui_ticking(); return; }
    if (!W.start) {
        W.start = t; W.top = 1;
        size_t n = (size_t)W.land->spot_h * (size_t)W.land->spot_w;
        W.spot = n ? malloc(n * sizeof *W.spot) : NULL;
        if (W.spot) for (size_t i = 0; i < n; i++) W.top = MAX(W.top, W.spot[i] = (float)(W.land->spot[i] / (W.land->amplitude + W.land->background)));
        choose(v, r);
        if (!W.cards) { land_end(); return; }
    }
    if (!W.end_at && t > W.start + 0.25 && (ui_mouse_pressed(0) || ui_mouse_pressed(1) || ui_mouse_pressed(2) || ui_wheel() != 0)) W.end_at = t;
    int most = 1;
    for (int i = 0; i < W.cards; i++) most = MAX(most, W.reg[W.card[i].reg].n);
    /* an mRNA takes the same time in every card */
    double at = t - W.start, first = 0.7, count = CLAMP(0.17 * most, 0.5, 1.5), leave = W.end_at ? CLAMP((t - W.end_at) / 0.15, 0, 1) : ramp(at, first + count + 1.1, 0.3);
    if (leave >= 1) { land_end(); return; }
    ui_moving();
    for (int i = 0; i < W.cards; i++) card_draw(v, r, &W.card[i], at, first, count / most, ramp(at, 0, 0.3) * (1 - leave));
}
