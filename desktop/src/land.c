/* land.c - Spot tuning, Decompose: how the dense regions were taken apart. Everything drawn is of the calculation: the denoised
   pixels, the gaussian of one mRNA that was fitted, the places where the mRNAs were found and their order. One line is one
   row of pixels, its height the brightness: grey the pixels, in colour the fit, which is the background and the sum of the
   gaussians found so far. The fit is worked out in all planes, and of both the brightest plane is shown, as in the image.
   Made for the eye are the pace and the smooth line between two pixels (it is right on every pixel). The result is in the
   layer list before this begins; a click or the wheel ends it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "land.h"
#include "stage.h"

typedef struct { int z, y, x; } Mol;                         /* pixels of the land, in the order in which they were found */
typedef struct { int first, n; double y, x, reach; } Reg;
enum { STEPS = 32 };
static struct {
    EngineLand *land;
    Color color;
    long as;
    int oy, ox;
    double start, end_at;
    Mol *mol; int n;
    Reg *reg; int regs, main;
    int h, w, steps;               /* the region that is shown: its pixels, and how many pictures there are of it */
    float *pixels, *fit;           /* fit: with 0, 1, .. steps mRNAs found; one mRNA = 1 */
    float top;                     /* the brightest */
} W;

void land_end(void) {
    if (!W.land) return;
    engine_land_release(W.land);
    free(W.mol); free(W.reg); free(W.pixels); free(W.fit);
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
    W.n = inside; W.regs = regions.n; W.main = -1;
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
static bool make_maps(void) {
    const EngineLand *k = W.land;
    const EngineCut *c = &k->cut[W.main];
    const Reg *g = &W.reg[W.main];
    if (!c->v) return false;
    size_t plane = (size_t)c->h * (size_t)c->w, n = plane * (size_t)c->d;
    W.h = c->h; W.w = c->w; W.steps = MIN(g->n, STEPS);
    float *sum = calloc(n, sizeof *sum);
    W.pixels = calloc(plane, sizeof(float)); W.fit = calloc(plane * (size_t)(W.steps + 1), sizeof(float));
    if (!sum || !W.pixels || !W.fit) { free(sum); return false; }
    double one = k->amplitude + k->background, f = k->amplitude / (k->voxel_z * k->voxel_yx * k->voxel_yx);
    for (int s = 0; s <= W.steps; s++) {                    /* (with more mRNAs than pictures several come at once) */
        for (int i = s ? (int)((i64)g->n * (s - 1) / W.steps) : 0; i < (int)((i64)g->n * s / W.steps); i++) {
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
        float *fit = W.fit + (size_t)s * plane, back = s ? (float)k->background : 0;
        for (size_t i = 0; i < plane; i++) {
            float a = 0;
            for (int z = 0; z < c->d; z++) a = MAX(a, back + sum[(size_t)z * plane + i]);
            fit[i] = (float)(a / one);
        }
    }
    free(sum);
    W.top = 1;
    for (size_t i = 0; i < plane; i++) {
        u16 a = 0;
        for (int z = 0; z < c->d; z++) a = MAX(a, c->v[(size_t)z * plane + i]);
        W.pixels[i] = (float)(a / one);
        W.top = MAX(W.top, W.pixels[i]);
    }
    return true;
}
static inline void curve(float t, float *w) {               /* Catmull-Rom: smooth, and right on every pixel */
    w[0] = ((-t + 2) * t - 1) * t / 2; w[1] = ((3 * t - 5) * t * t + 2) / 2; w[2] = ((-3 * t + 4) * t + 1) * t / 2; w[3] = (t - 1) * t * t / 2;
}
/* the row y of a picture, between its pixels */
static float along(const float *m, int y, double x) {
    if (y < 0 || y >= W.h) return 0;
    m += (size_t)y * (size_t)W.w;
    int ix = (int)floor(x);
    float b[4], s = 0;
    curve((float)(x - ix), b);
    for (int i = 0; i < 4; i++) s += b[i] * m[CLAMP(ix + i - 1, 0, W.w - 1)];
    return MAX(s, 0);
}
static double ramp(double t, double from, double len) { return ui_smooth(CLAMP((t - from) / len, 0, 1)); }
static void ring(double x, double y, double rad, double thick, Color c) {
    int n = CLAMP((int)rad, 16, 90);
    for (int i = 0; i < n; i++) draw_line(x + rad * cos(2 * M_PI * i / n), y + rad * sin(2 * M_PI * i / n), x + rad * cos(2 * M_PI * (i + 1) / n), y + rad * sin(2 * M_PI * (i + 1) / n), thick, c);
}
void land_draw(Viewer *v, Rect r) {
    if (!W.land) return;
    double t = ui_time();
    if (W.as != v->emptied || !ui_motion) { land_end(); return; }
    if (!__atomic_load_n(&W.land->ready, __ATOMIC_ACQUIRE)) { ui_ticking(); return; }
    if (!W.start) {
        W.start = t;
        double cy = v->oy + r.h / 2.0 / v->zoom - W.oy, cx = v->ox + r.w / 2.0 / v->zoom - W.ox, hy = r.h / 2.0 / v->zoom, hx = r.w / 2.0 / v->zoom;
        for (int k = 0; k < W.regs; k++) {                  /* of the regions in view the one with the most mRNAs */
            const Reg *g = &W.reg[k];
            if (fabs(g->y - cy) < hy && fabs(g->x - cx) < hx && (W.main < 0 || g->n > W.reg[W.main].n)) W.main = k;
        }
        if (W.main < 0 || !make_maps()) { land_end(); return; }
    }
    if (!W.end_at && t > W.start + 0.25 && (ui_mouse_pressed(0) || ui_mouse_pressed(1) || ui_mouse_pressed(2) || ui_wheel() != 0)) W.end_at = t;
    const Reg *g = &W.reg[W.main];
    double at = t - W.start, first = 0.7, count = CLAMP(0.17 * g->n, 0.5, 1.5), leave = W.end_at ? CLAMP((t - W.end_at) / 0.15, 0, 1) : ramp(at, first + count + 1.0, 0.3);
    if (leave >= 1) { land_end(); return; }
    ui_moving();
    double alpha = ramp(at, 0, 0.3) * (1 - leave), done = CLAMP((at - first) / count, 0, 1), step = done * W.steps;

    /* the card stands beside the region, which has a ring */
    int half = (int)ceil(g->reach) + 9, cw = MIN(S(320), r.w - S(24)), ch = S(214), gap = S(40);
    double rx = r.x + (g->x + W.ox + 0.5 - v->ox) * v->zoom, ry = r.y + (g->y + W.oy + 0.5 - v->oy) * v->zoom, mark = MAX(half * v->zoom, 9 * ui_scale);
    Rect card = rect((int)(rx + mark) + gap, (int)ry - ch / 2, cw, ch);
    if (card.x + cw > r.x + r.w - S(12)) card.x = (int)(rx - mark) - gap - cw;
    card.x = CLAMP(card.x, r.x + S(12), MAX(r.x + r.w - cw - S(12), r.x + S(12))); card.y = CLAMP(card.y, r.y + S(12), MAX(r.y + r.h - ch - S(12), r.y + S(12)));
    if (card.x > rx + mark || card.x + cw < rx - mark) {
        bool right = card.x > rx;
        draw_line(right ? rx + mark : rx - mark, ry, right ? card.x : card.x + cw, CLAMP(ry, card.y + S(12), card.y + ch - S(12)), 1.2 * ui_scale, color_alpha(0xffffffff, 0.45 * alpha));
    }
    ring(rx, ry, mark, 1.2 * ui_scale, color_alpha(0xffffffff, 0.6 * alpha));
    const Color paper = 0xff1b1e24;
    draw_round(card, S(10), color_alpha(paper, alpha));

    /* from the back to the front; every line covers what is behind it */
    int rows = 2 * half + 1, middle_y = (int)floor(g->y + 0.5) - W.land->cut[W.main].y0, s0 = CLAMP((int)step, 0, W.steps), s1 = MIN(s0 + 1, W.steps);
    size_t plane = (size_t)W.h * (size_t)W.w;
    double middle_x = g->x - W.land->cut[W.main].x0, left = card.x + S(76), wd = cw - S(94), top = card.y + 0.52 * ch, down = 0.38 * ch / (rows - 1);
    double up = ramp(at, 0.1, 0.5) * 0.50 * ch / MAX(W.top, 1.5), come = ramp(step - s0, 0, 0.6);
    Color fit = color_mix(W.color, 0xffffffff, 0.15);
    for (int i = 0; i < rows; i++) {
        int row = middle_y - half + i;
        double base = top + i * down, pa = 0, pb = 0;
        for (int x = 0; x <= (int)wd; x++) {
            double px = middle_x - half + x / wd * 2 * half, f0 = along(W.fit + (size_t)s0 * plane, row, px), f1 = along(W.fit + (size_t)s1 * plane, row, px);
            double a = base - along(W.pixels, row, px) * up, b = base - (f0 + (f1 - f0) * come) * up;
            draw_rect(rect((int)left + x, (int)MIN(a, b), 1, MAX((int)(base + down) - (int)MIN(a, b), 1)), color_alpha(paper, alpha));
            if (x) {
                draw_line(left + x - 1, pa, left + x, a, 1.2 * ui_scale, color_alpha(0xffa9b0bc, 0.85 * alpha));
                double seen = CLAMP((base - b) / MAX(up, 1) * 4 - 0.4, 0, 1) * MIN(step * 2, 1);       /* where the fit is next to nothing the grey line is enough */
                if (seen > 0) draw_line(left + x - 1, pb, left + x, b, 1.4 * ui_scale, color_alpha(fit, alpha * seen));
            }
            pa = a; pb = b;
        }
    }
    double bar = card.y + ch - S(14);                       /* how high one mRNA is */
    draw_line(card.x + S(16), bar, card.x + S(16), bar - up, 2 * ui_scale, color_alpha(0xffd5d9e0, alpha));
    draw_text(card.x + S(22), (int)(bar - up / 2) - S(7), "1 mRNA", FONT_SMALL, color_alpha(0xffd5d9e0, alpha * ramp(at, 0.3, 0.3)));
    char text[80];
    int now_ = CLAMP((int)(done * g->n + 0.3), 0, g->n);
    if (now_) snprintf(text, sizeof text, "fitted with %d mRNA%s", now_, now_ == 1 ? "" : "s"); else snprintf(text, sizeof text, "measured (denoised)");
    draw_text_in(rect(card.x + S(14), card.y + S(8), cw - S(28), S(22)), text, FONT_NORMAL, color_alpha(T.text, alpha), ALIGN_LEFT);
}
