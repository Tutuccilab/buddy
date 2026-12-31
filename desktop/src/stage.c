/* stage.c - Spot tuning at work: what a detection has found so far, drawn over the image while it goes on, and at the end
   how its cut makes spots out of candidates. Everything that is drawn is what the detection worked out (EngineLook and
   its candidates, engine.h); only the pace is made for the eye. The result is there before the last part begins: a
   click, the wheel or a key ends it at once. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "stage.h"
#include "land.h"

enum { NOTHING, GLINT, LOG };
static struct {
    int kind;
    EngineLook *look;
    Color color;
    long as;                       /* the image it belongs to: Viewer.emptied */
    double started, pic_at, done_at, end_at;     /* 0: not yet */
    double *born;                  /* Glint, per block: when its answer appears */
    double last_born;
    int blocks_seen;
    const Peak *peak; int n;       /* the brightest first */
    double cut, top;
    char channel[48];
    int oy, ox;                    /* where the look lies in the image: it can be of an area */
} Q;
static struct { const Peak *peak; int n; double set, level; Color color; } P;       /* a threshold that is being tried, for this frame */

static void drop(void) {
    engine_look_release(Q.look);
    free(Q.born);
    memset(&Q, 0, sizeof Q);
    viewer_no_fade = false;
}
EngineLook *stage_start(bool glint, const char *channel, Color c, Area part) {
    drop();
    viewer_over = stage_draw;
    if (!ui_motion) return NULL;
    Q.look = engine_look_new(part.y1 - part.y0, part.x1 - part.x0, glint);
    if (!Q.look) return NULL;
    if (glint) Q.born = calloc((size_t)Q.look->bh * (size_t)Q.look->bw + 1, sizeof(double));
    Q.kind = glint ? GLINT : LOG; Q.oy = part.y0; Q.ox = part.x0;
    viewer_no_fade = true;
    __atomic_add_fetch(&Q.look->refs, 1, __ATOMIC_ACQ_REL);
    Q.color = c; Q.as = A.viewer->emptied; Q.started = now();
    snprintf(Q.channel, sizeof Q.channel, "%s", channel);
    return Q.look;
}
void stage_result(const Peak *peak, int n, double cut) {
    if (!Q.kind) return;
    Q.peak = peak; Q.n = n; Q.cut = cut; Q.top = n ? peak[0].v : cut;
    Q.done_at = now();
}
void stage_end(void) { drop(); P.peak = NULL; }
void stage_try(const Peak *peak, int n, double set, double level, Color c) {
    viewer_over = stage_draw;
    P.peak = peak; P.n = n; P.set = set; P.level = level; P.color = c;
}
int stage_count(const Peak *peak, int n, double level) {    /* how many are at or above it */
    int lo = 0, hi = n;
    while (lo < hi) { int m = (lo + hi) / 2; if (peak[m].v >= level) lo = m + 1; else hi = m; }
    return lo;
}

/* ---- the clock of the last part ---- */
static double part_start(void) {                            /* when the candidates come: after the pictures before it */
    double t = Q.done_at;
    if (Q.kind == GLINT) t = MAX(t, Q.last_born + 0.45);
    else if (Q.pic_at) t = MAX(t, Q.pic_at + 0.75);
    return t;
}
static double sweep_start(void) { return part_start() + (Q.kind == GLINT ? 0.5 : 0.05); }
enum { SWEEP_MS = 1100 };
static double level_at(double t) {
    double u = CLAMP((t - sweep_start()) / (SWEEP_MS / 1000.0), 0, 1);
    u = u * u * (3 - 2 * u);
    if (Q.kind == GLINT) return Q.cut * u * u;              /* most candidates have a score close to 0 */
    double a = log(MAX(Q.top, 2)), b = log(MAX(Q.cut, 1));
    return u >= 1 ? Q.cut : exp(a + (b - a) * u);
}
bool stage_level(const char *channel, double *level) {      /* where the cut is on its way; false: it stands still */
    if (!Q.kind || Q.as != A.viewer->emptied || strcmp(channel, Q.channel)) return false;
    if (Q.end_at || !Q.done_at || ui_time() > sweep_start() + SWEEP_MS / 1000.0) return false;
    *level = level_at(ui_time());
    return true;
}
/* the first peaks of the list that are spots at this level: Glint keeps score >= cut, LoG detection value > threshold (whole numbers) */
static int over(double level) { return stage_count(Q.peak, Q.n, Q.kind == LOG ? floor(level) + 1 : level); }

/* ---- drawing ---- */
typedef struct { const Viewer *v; Rect r; u32 *px; int pw, step, x0, y0, x1, y1, front; double alpha, deep, t; const int *col; } Paint;
enum { ROWS = 16 };
static inline int brightest(const u8 *p, int w, int h, int y, int x, int step) {      /* a small picture of a large image still shows every spot */
    int best = 0;
    for (int b = y; b < MIN(y + step, h); b++) for (int a = x; a < MIN(x + step, w); a++) best = MAX(best, p[(size_t)b * (size_t)w + (size_t)a]);
    return best;
}
static void paint_rows(void *ctx, int part) {
    const Paint *j = ctx;
    const EngineLook *k = Q.look;
    int cr = (int)(Q.color >> 16 & 255), cg = (int)(Q.color >> 8 & 255), cb = (int)(Q.color & 255), al = (int)(256 * j->alpha);
    for (int y = j->y0 + part * ROWS; y < MIN(j->y0 + (part + 1) * ROWS, j->y1); y++) {
        int iy = CLAMP((int)(j->v->oy + (y - j->r.y + 0.5) / j->v->zoom), 0, k->h - 1);
        u32 *px = j->px + (size_t)y * (size_t)j->pw;
        const double *born = Q.kind == GLINT ? Q.born + (iy / LOOK_BLOCK) * k->bw : NULL;
        for (int x = j->x0; x < j->x1; x++) {
            int ix = j->col[x - j->x0];
            int p = brightest(k->pic, k->w, k->h, iy, ix, j->step), r, g, b;
            if (Q.kind == LOG) {
                if (x >= j->front) continue;
                int white = MAX(p - 215, 0) * 3;
                r = p * cr / 255 + white; g = p * cg / 255 + white; b = p * cb / 255 + white;
            } else {
                double age = born[ix / LOOK_BLOCK] ? j->t - born[ix / LOOK_BLOCK] : -1;
                if (age < 0) { r = p * 100 / 255; g = p * 118 / 255; b = p * 150 / 255; }      /* what the network is still to read */
                else {
                    int a = brightest(k->answer, k->w, k->h, iy, ix, j->step), white = MAX(a - 128, 0);
                    r = p * 26 / 255 + a * 20 / 255 + white * 3 / 2; g = p * 32 / 255 + a * 225 / 255 + white / 3; b = p * 44 / 255 + a * 250 / 255 + white / 4;
                    if (age < 0.7) {                 /* the light of a block that has just come: a rim, a breath inside, and brighter spots */
                        double f = 1 - age / 0.7;
                        int dx = MIN(ix % LOOK_BLOCK, LOOK_BLOCK - 1 - ix % LOOK_BLOCK), dy = MIN(iy % LOOK_BLOCK, LOOK_BLOCK - 1 - iy % LOOK_BLOCK), in = MIN(dx, dy);
                        int q = (int)((in == 0 ? 95 : 26 + p * 3 / 4 + a) * f * f);
                        r += q / 4; g += q * 3 / 4; b += q;
                    }
                }
            }
            r = (int)(MIN(r, 255) * j->deep); g = (int)(MIN(g, 255) * j->deep); b = (int)(MIN(b, 255) * j->deep);
            int o = (int)px[x], or = o >> 16 & 255, og = o >> 8 & 255, ob = o & 255;
            px[x] = (u32)(or + ((r - or) * al >> 8)) << 16 | (u32)(og + ((g - og) * al >> 8)) << 8 | (u32)(ob + ((b - ob) * al >> 8));
        }
    }
}
/* a soft dot of light, added to what is there; strength 0..1 */
static void glow(const Rect *c, u32 *px, int pw, double x, double y, double rad, Color color, double strength) {
    int x0 = MAX((int)(x - rad), c->x), x1 = MIN((int)(x + rad) + 1, c->x + c->w - 1), y0 = MAX((int)(y - rad), c->y), y1 = MIN((int)(y + rad) + 1, c->y + c->h - 1);
    float rr = (float)(1 / (rad * rad)), s = (float)(strength * 256);
    int cr = (int)(color >> 16 & 255), cg = (int)(color >> 8 & 255), cb = (int)(color & 255);
    for (int b = y0; b <= y1; b++) {
        float dy = (float)(b + 0.5 - y);
        for (int a = x0; a <= x1; a++) {
            float dx = (float)(a + 0.5 - x), q = 1 - (dx * dx + dy * dy) * rr;
            if (q <= 0) continue;
            int m = (int)(q * MIN(q * 1.6f, 1) * s);
            u32 *p = &px[(size_t)b * (size_t)pw + (size_t)a];
            int r = (int)(*p >> 16 & 255) + (cr * m >> 8), g = (int)(*p >> 8 & 255) + (cg * m >> 8), l = (int)(*p & 255) + (cb * m >> 8);
            *p = (u32)MIN(r, 255) << 16 | (u32)MIN(g, 255) << 8 | (u32)MIN(l, 255);
        }
    }
}
static void say(Rect r, const char *text, double alpha) {
    int w = MIN(text_width(text, FONT_NORMAL) + S(28), r.w - S(24));
    Rect p = rect(r.x + S(12), r.y + r.h - S(42), w, S(30));
    draw_round(p, S(15), color_alpha(0xe8181b21, alpha));
    draw_text_in(rect(p.x + S(14), p.y, p.w - S(20), p.h), text, FONT_NORMAL, color_alpha(T.text, alpha), ALIGN_LEFT);
}
static double sx(const Viewer *v, Rect r, double x) { return r.x + (x + 0.5 - v->ox) * v->zoom; }
static double sy(const Viewer *v, Rect r, double y) { return r.y + (y + 0.5 - v->oy) * v->zoom; }
static double dot_size(const Viewer *v) { return CLAMP(3.2 * v->zoom, 1.9 * ui_scale, 9 * ui_scale); }

/* a dot laid over what is there, so that its colour is the same on a bright spot and on the dark: added light would turn white there */
static void dot(const Rect *c, u32 *px, int pw, double x, double y, double rad, Color color, double alpha) {
    double dark = rad + ui_scale;                              /* with a fine dark edge */
    int x0 = MAX((int)(x - dark - 1), c->x), x1 = MIN((int)(x + dark + 1), c->x + c->w - 1), y0 = MAX((int)(y - dark - 1), c->y), y1 = MIN((int)(y + dark + 1), c->y + c->h - 1);
    float al = (float)(alpha * 256), R = (float)rad + 0.5f, D = (float)dark + 0.5f, D2 = D * D;
    for (int b = y0; b <= y1; b++) {
        float dy = (float)(b + 0.5 - y);
        for (int a = x0; a <= x1; a++) {
            float dx = (float)(a + 0.5 - x), d2 = dx * dx + dy * dy;
            if (d2 >= D2) continue;
            float d = sqrtf(d2);
            u32 in = (u32)(CLAMP(R - d, 0.f, 1.f) * 256), out = (u32)(MIN(D - d, 1.f) * al * 0.6f), m = (u32)(al * (float)in / 256), *p = &px[(size_t)b * (size_t)pw + (size_t)a], o = *p;
            o = ((o & 0xff00ff) * (256 - out) >> 8 & 0xff00ff) | ((o & 0x00ff00) * (256 - out) >> 8 & 0x00ff00);
            *p = (((color & 0xff00ff) * m + (o & 0xff00ff) * (256 - m)) >> 8 & 0xff00ff) | (((color & 0x00ff00) * m + (o & 0x00ff00) * (256 - m)) >> 8 & 0x00ff00);
        }
    }
}
Color stage_kept_color(Color channel) {                     /* blue: no FISH channel, not the red and white of the others; for a blue channel orange */
    int r = channel >> 16 & 255, g = channel >> 8 & 255, b = channel & 255;
    return b > 150 && b > 1.25 * r && b > 1.25 * g ? 0xffffa53a : 0xff4a90ff;
}
static void draw_try(Viewer *v, Rect r) {                   /* the slider is off the last Run: which spots stay, which would come, which would go */
    int was = stage_count(P.peak, P.n, floor(P.set) + 1), is = stage_count(P.peak, P.n, floor(P.level) + 1), pw, both = MIN(was, is);
    u32 *px = ui_pixels(&pw);
    Rect c = rect_and(r, clip_now());
    double rad = dot_size(v);
    bool plane = v->nz > 1 && !v->max_proj;
    for (int i = MIN(MAX(was, is), both + 40000) - 1; i >= 0; i--) {      /* the brightest last, on top */
        if (i == both - 1 && both > 60000) i = 59999;
        const Peak *q = &P.peak[i];
        if (plane && fabs(q->z - v->z) > 3) continue;
        double x = sx(v, r, q->x), y = sy(v, r, q->y);
        if (x < c.x - 2 * rad || x > c.x + c.w + 2 * rad || y < c.y - 2 * rad || y > c.y + c.h + 2 * rad) continue;
        dot(&c, px, pw, x, y, i < both || is > was ? rad * 1.35 : rad * 0.95, i < both ? stage_kept_color(P.color) : is > was ? STAGE_ADDED : STAGE_DROPPED, i < both || is > was ? 1 : 0.85);
    }
}
void stage_draw(Viewer *v, Rect r) {
    if (land_draw(v, r)) { P.peak = NULL; return; }
    if (P.peak && !Q.kind) draw_try(v, r);
    P.peak = NULL;
    if (!Q.kind) return;
    double t = ui_time();
    if (Q.as != v->emptied || !ui_motion) { drop(); return; }
    if (Q.done_at && !Q.end_at && (ui_mouse_pressed(0) || ui_mouse_pressed(1) || ui_mouse_pressed(2) || ui_wheel() != 0)) Q.end_at = t;
    EngineLook *k = Q.look;
    ui_ticking();
    if (!__atomic_load_n(&k->pic_ready, __ATOMIC_ACQUIRE)) { if (Q.done_at && t > Q.done_at + 0.5) drop(); return; }
    if (!Q.pic_at) Q.pic_at = t;
    if (Q.kind == GLINT) {                                 /* the blocks that got their answer since the last picture; those that came together light up from left to right */
        for (int b = 0; b < k->bh * k->bw; b++) if (!Q.born[b] && __atomic_load_n(&k->done[b], __ATOMIC_ACQUIRE)) {
            Q.born[b] = MAX(t, Q.pic_at + 0.35) + 0.3 * (b % k->bw) / k->bw;
            Q.last_born = MAX(Q.last_born, Q.born[b]);
            Q.blocks_seen++;
        }
    }
    double leave = 0;
    if (Q.done_at) {
        double end = Q.end_at ? Q.end_at : sweep_start() + SWEEP_MS / 1000.0 + 0.45;
        leave = CLAMP((t - end) / (Q.end_at ? 0.15 : 0.5), 0, 1);
        if (leave >= 1) { drop(); return; }
    }
    double shown = 1 - ui_smooth(leave), part = Q.done_at ? CLAMP((t - part_start()) / 0.4, 0, 1) : 0;
    if (Q.done_at || t - Q.pic_at < 1 || t < Q.last_born + 0.7) ui_moving();
    Rect c = rect_and(r, clip_now());
    int pw;
    Viewer moved = *v;                                      /* the same view, counted from the corner of the look */
    moved.oy -= Q.oy; moved.ox -= Q.ox;
    const Viewer *whole = v;
    v = &moved;
    Paint j = { .v = v, .r = r, .step = CLAMP((int)ceil(1 / v->zoom - 0.05), 1, 4), .t = t };
    j.px = ui_pixels(&pw); j.pw = pw;
    j.x0 = MAX(c.x, (int)floor(r.x - v->ox * v->zoom)); j.y0 = MAX(c.y, (int)floor(r.y - v->oy * v->zoom));
    j.x1 = MIN(c.x + c.w, (int)ceil(r.x + (k->w - v->ox) * v->zoom)); j.y1 = MIN(c.y + c.h, (int)ceil(r.y + (k->h - v->oy) * v->zoom));
    if (whole->areas && whole->area_on) {                   /* an area: not what was computed around it */
        Area f = whole->area;
        j.x0 = MAX(j.x0, (int)ceil(sx(whole, r, f.x0 - 0.5))); j.y0 = MAX(j.y0, (int)ceil(sy(whole, r, f.y0 - 0.5)));
        j.x1 = MIN(j.x1, (int)floor(sx(whole, r, f.x1 - 0.5))); j.y1 = MIN(j.y1, (int)floor(sy(whole, r, f.y1 - 0.5)));
    }
    if (j.x1 <= j.x0 || j.y1 <= j.y0) return;
    int *col = malloc(sizeof(int) * (size_t)(j.x1 - j.x0));
    if (!col) return;
    for (int x = j.x0; x < j.x1; x++) col[x - j.x0] = CLAMP((int)(v->ox + (x - r.x + 0.5) / v->zoom), 0, k->w - 1);
    j.col = col;
    double wipe = ui_smooth(CLAMP((t - Q.pic_at) / 0.75, 0, 1));
    j.front = j.x0 + (int)(wipe * (j.x1 - j.x0));
    j.alpha = shown * (Q.kind == GLINT ? ui_smooth(CLAMP((t - Q.pic_at) / 0.4, 0, 1)) : 1) * 0.88;     /* the cells stay visible, faintly */
    j.deep = 1 - 0.45 * ui_smooth(part);
    parallel_draw((j.y1 - j.y0 + ROWS - 1) / ROWS, paint_rows, &j);
    free(col);
    if (Q.kind == LOG && wipe < 1) for (int i = 0; i < S(26); i++) {
        int x = j.front - i;
        double f = 1 - (double)i / S(26);
        if (x >= j.x0 && x < j.x1) draw_rect(rect(x, j.y0, 1, j.y1 - j.y0), color_alpha(0xffcfe6ff, 0.5 * f * f));
    }
    char text[200];
    if (part <= 0) {
        if (Q.kind == LOG) snprintf(text, sizeof text, "LoG filter: what is as large as a spot stays, the haze goes (all planes)");
        else if (!Q.blocks_seen) snprintf(text, sizeof text, "What the network reads: background removed (all planes)");
        else snprintf(text, sizeof text, "%d %%   Glint's answer: the brighter, the surer that there is an mRNA (all planes)", 100 * Q.blocks_seen / (k->bh * k->bw));
        say(r, text, shown);
        return;
    }
    /* the candidates and the cut */
    const Viewer *at = whole;
    double level = level_at(t), rad = dot_size(v), sweep = CLAMP((t - sweep_start()) / (SWEEP_MS / 1000.0), 0, 1), hold = CLAMP((t - sweep_start() - SWEEP_MS / 1000.0) / 0.4, 0, 1);
    Color light = color_mix(Q.color, 0xffffffff, 0.35);
    int kept = over(Q.cut);
    u32 *px = j.px;
    for (int i = 0; i < MIN(Q.n, 60000); i++) {              /* (no more dots than that fit in the time of a picture) */
        const Peak *q = &Q.peak[i];
        double s, big = 1;
        Color dot = light;
        if (Q.kind == GLINT) {
            s = CLAMP((t - part_start() - ((u32)i * 2654435761u >> 16) / 65536.0 * 0.35) / 0.15, 0, 1) * (i < kept ? 0.3 + 0.7 * q->v : q->v);      /* as bright as its score */
            if (i >= kept) { dot = 0xff9fb4c8; if (q->v < level) s *= MAX(1 - (level - q->v) / 0.06, 0); }      /* the cut has passed it: it goes out */
            else if (sweep > 0) { s = MAX(s, 0.3 + 0.7 * sweep); big = 1 + 0.35 * sweep; }
        } else if (i >= kept) {                            /* below the threshold: seen for a moment, then gone */
            if (q->v < 0.4 * Q.cut || i > kept + 20000) break;
            s = 0.35 * sweep * sweep * sweep * (1 - hold); dot = 0xff9fb4c8;
        } else {
            if (sweep < 1 && q->v < level) break;
            double fresh = 1 - CLAMP(log(q->v / MAX(level, 1)) / 0.3, 0, 1);
            if (sweep >= 1) fresh *= 1 - hold;
            s = 0.75 + 0.25 * fresh; big = 1 + 0.9 * fresh;
        }
        if (s > 0.01) glow(&c, px, pw, sx(at, r, q->x), sy(at, r, q->y), rad * big, dot, s * shown);
    }
    int above = over(level);
    if (Q.kind == GLINT) snprintf(text, sizeof text, sweep < 1 ? "%d candidates in all planes: %d above score %.2f" : "%d candidates in all planes: %d spots above score %.2f, the cut Glint chose", Q.n, above, level);
    else snprintf(text, sizeof text, "threshold %.0f: %d spot%s in all planes", level, above, above == 1 ? "" : "s");
    say(r, text, shown);
}

/* ---- how many peaks there are of every height, with the cut: bars on a log scale, so that a few still show ---- */
void stage_histogram(Rect r, const char *name, const double *count, int n, double lo, double hi, double cut, Color c, const char *unit) {
    double most = 1;
    for (int i = 0; i < n; i++) most = MAX(most, log1p(count[i]));
    draw_round(r, S(4), T.field);
    Rect in = rect(r.x + S(8), r.y + S(6), r.w - S(16), r.h - S(6));
    double w = (double)in.w / n, at = in.x + (cut - lo) / (hi - lo) * in.w;
    ui_push_id(name, 0);
    for (int i = 0; i < n; i++) {
        double full = ui_ease(ui_id("bar") + (Id)i * 7919u, log1p(count[i]) / most, 0.25);
        int h = (int)(full * (in.h - S(4)) + 0.5), x0 = in.x + (int)(i * w), x1 = in.x + (int)((i + 1) * w);
        if (count[i] > 0) h = MAX(h, 1);
        bool above = lo + (i + 0.5) * (hi - lo) / n >= cut;
        draw_rect(rect(x0, in.y + in.h - h, MAX(x1 - x0 - 1, 1), h), above ? color_mix(c, 0xffffffff, 0.15) : T.border_strong);
        Rect col = rect(x0, r.y, MAX(x1 - x0, 1), r.h);
        if (ui_hovered(col)) {
            char tip[120];
            snprintf(tip, sizeof tip, "%s %g to %g: %.0f (bars on a log scale)", unit, lo + i * (hi - lo) / n, lo + (i + 1) * (hi - lo) / n, count[i]);
            draw_rect(rect(x0, r.y + S(2), MAX(x1 - x0 - 1, 1), r.h - S(2)), color_alpha(0xffffffff, 0.08));
            ui_tooltip_now(tip);
        }
    }
    ui_pop_id();
    if (cut >= lo && cut <= hi) draw_line(at, r.y + S(2), at, r.y + r.h, 1.6 * ui_scale, 0xffffffff);
}
