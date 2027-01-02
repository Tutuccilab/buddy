/* bleach.c - Photobleach (see bleach.h). The rules are in bleach_rules.c; here are the drawing and the keys.

   The cells of the image rise above the field and then sink in the same pattern; an objective below the glass sends flashes of light
   up. Every hit takes a part of the light of a cell, and a bleached cell falls apart into its spots. Cells with more spots
   need more light. It only reads the copy of the picture that snake.c made. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "bleach.h"
#include "bleach_rules.h"
#include "app.h"

typedef struct { double x, y, vx, vy, size, life, age; Color color; } Spark;
enum { SPARKS = 700 };
static struct {
    int state;
    bool bare, mouse, held;                                /* mouse: it steers, until a key does; held: Space or the button was down when the game ended */
    BreakPicture p;
    BreakCell *cell; int cells;
    BleachShape *shape; int *rows;                         /* rows: the top and low of all shapes */
    double *struck;                                        /* per cell: when it was hit last */
    Bleach b;
    double last, over, shone, landed, praise;              /* times: of the last frame, the end, the last flash, the last landing, the new round */
    double land_x;
    bool gift;                                             /* the last round gave a chance back */
    Spark spark[SPARKS]; int sparks;
    int mouse_x, best; bool record;
    u32 dice;
} L;

static double chance(void) { L.dice = L.dice * 1664525u + 1013904223u; return (L.dice >> 8) / 16777216.0; }
int bleach_state(void) { return L.state; }
bool bleach_bare(void) { return L.bare; }
int bleach_score(void) { return L.b.score; }
void bleach_line(char *out, size_t cap) {
    int n = L.b.chances;
    snprintf(out, cap, L.state == OVER ? "round %d" : n == 1 ? "round %d, 1 chance left" : "round %d, %d chances left", L.b.round, n);
}
void bleach_end(void) {
    mem_free(L.cell); mem_free(L.shape); mem_free(L.rows); mem_free(L.struck);
    bleach_free(&L.b);
    memset(&L, 0, sizeof L);
}
static void fresh(void) {
    L.dice = (u32)(now() * 1000);
    bleach_start(&L.b, L.p.w, L.p.h, L.shape, L.cells, (u64)(now() * 1e6));
    L.state = READY; L.bare = L.record = false; L.sparks = 0; L.shone = L.landed = L.praise = 0;
    for (int i = 0; i < L.cells; i++) L.struck[i] = 0;
}
void bleach_new(const BreakPicture *p, const BreakCell *cells, int n) {
    bleach_end();
    L.p = *p; L.cells = n;
    L.best = (int)json_num(viewer_setting("bleach_best"), 0);
    L.cell = NEW(BreakCell, (size_t)n + 1); L.shape = NEW(BleachShape, (size_t)n + 1); L.struck = NEW(double, (size_t)n + 1);
    size_t columns = 0;
    int top = 0;
    for (int i = 0; i < n; i++) { L.cell[i] = cells[i]; columns += (size_t)MAX(cells[i].box.w, 0); top = MAX(top, cells[i].spots); }
    int *at = L.rows = NEW(int, 2 * columns + 1);
    for (int i = 0; i < n; i++) {
        Rect b = cells[i].box;
        int *first = at, *low = at + MAX(b.w, 0);
        at += 2 * MAX(b.w, 0);
        for (int x = 0; x < b.w; x++) for (int y = 0; y < b.h; y++) {
            size_t k = (size_t)(b.y + y) * (size_t)p->w + (size_t)(b.x + x);
            if (p->of[k] != i + 1 || p->cover[k] < 128) continue;
            if (!low[x]) first[x] = y;
            low[x] = y + 1;
        }
        L.shape[i] = (BleachShape){ b.x, b.y, b.w, b.h, 1 + (top ? (int)((BLEACH_HITS - 1.0) * cells[i].spots / top + 0.5) : 0), first, low };
    }
    fresh();
}
static void play(void) { L.state = PLAYING; L.bare = true; L.last = now(); L.mouse = false; L.mouse_x = ui_mouse_x(); ui_refresh(); }
void bleach_rest(void) { if (L.state == PLAYING) { L.state = PAUSED; ui_refresh(); } }
void bleach_go(void) {
    if (L.state == PLAYING) L.state = PAUSED;
    else if (L.state == OVER) { if (now() - L.over > 0.5) { fresh(); play(); } }
    else play();
    ui_refresh();
}

/* ================================================================================== what happens */
static BreakMap M;                                         /* of the last frame */
static double to_field(int x) { return M.zoom > 0 ? MAX((x + 0.5 - M.x) / M.zoom, 0) : 0; }
/* the cell falls apart: its brightest spots fly off in their own colours */
static void burst(int cell, double x, double y) {
    const BreakCell *c = &L.cell[cell];
    Rect b = c->box;
    int n = CLAMP(c->spots, 10, 40);
    for (int i = 0; i < n && L.sparks < SPARKS; i++) {
        int bx = b.w / 2, by = b.h / 2, most = -1;
        for (int go = 0; go < 14; go++) {
            int u = (int)(chance() * b.w), v = (int)(chance() * b.h);
            size_t k = (size_t)(b.y + v) * (size_t)L.p.w + (size_t)(b.x + u);
            u32 q = L.p.cell[k];
            int light = (int)((q >> 16 & 255) + (q >> 8 & 255) + (q & 255));
            if (L.p.of[k] == cell + 1 && light > most) { most = light; bx = u; by = v; }
        }
        u32 q = L.p.cell[(size_t)(b.y + by) * (size_t)L.p.w + (size_t)(b.x + bx)];
        double dx = (bx - b.w / 2.0) / b.w, dy = (by - b.h / 2.0) / b.h, v = L.p.h * (0.25 + 0.35 * chance());
        L.spark[L.sparks++] = (Spark){ x + bx, y + by, v * (dx + 0.3 * (chance() - 0.5)), v * (dy + 0.3 * (chance() - 0.5)), 0.0030 + 0.0022 * chance(), 0.5 + 0.5 * chance(), 0, color_mix(0xff000000 | q, 0xffffffff, 0.25) };
    }
}
static void advance(double move, double aim, bool fire) {
    if (L.state != PLAYING) return;
    if (dialog_open()) { L.state = PAUSED; return; }
    double t = now(), run = t - L.last;
    L.last = t;
    if (run > 0.3) run = 0.016;                            /* the window stood still: no leap */
    while (run > 1e-6 && L.state == PLAYING) {
        double dt = MIN(run, 1 / 60.0), before = L.b.reload;
        run -= dt;
        int chances = L.b.chances;
        bleach_step(&L.b, dt, move, aim, fire);
        if (L.b.reload > before) L.shone = t;
        for (int i = 0; i < L.b.events; i++) {
            int c = L.b.event[i].cell;
            switch (L.b.event[i].kind) {
            case BLEACH_HIT: L.struck[c] = t; break;
            case BLEACH_GONE: L.struck[c] = 0; burst(c, L.b.event[i].x, L.b.event[i].y); break;
            case BLEACH_LANDED: L.struck[c] = 0; L.landed = t; L.land_x = L.b.event[i].x + L.shape[c].w / 2.0; break;
            case BLEACH_ROUND: L.praise = t; L.gift = L.b.chances > chances; break;
            }
        }
        for (int i = 0; i < L.sparks; i++) {
            Spark *s = &L.spark[i];
            s->age += dt; s->x += s->vx * dt; s->y += s->vy * dt; s->vx *= 1 - 1.5 * dt; s->vy *= 1 - 1.5 * dt;
            if (s->age >= s->life) { L.spark[i] = L.spark[--L.sparks]; i--; }
        }
        if (L.b.over) {
            L.state = OVER; L.over = t; L.held = true;
            L.record = L.b.score > L.best && L.b.score > 0;
            if (L.record) { L.best = L.b.score; viewer_setting_set("bleach_best", json_int(L.best)); viewer_settings_save(); }
        }
    }
}
/* called before the drawing of the next frame */
void bleach_keys(Rect field) {
    bool space = ui_key(' ', 0), left = ui_key(KEY_LEFT, 0) | ui_key('A', 0), right = ui_key(KEY_RIGHT, 0) | ui_key('D', 0);
    bool in = ui_hovered(field), click = in && ui_mouse_pressed(0);
    bool free = !dialog_open();
    bool shine = free && (space || plat_key_held(' ') || (in && ui_mouse_down(0)));
    if (ui_key('P', 0) || ui_key(KEY_ENTER, 0)) { bleach_go(); return; }
    if (L.state != PLAYING) {
        if (!shine) L.held = false;
        if (L.held) ui_wake_in(0.05);                      /* letting go makes no event */
        if (L.held) return;                                /* still down from the game that ended: that does not start the next one */
        if (space || click || ((left || right) && L.state != OVER)) { bleach_go(); L.mouse = click; }
        return;
    }
    left |= free && (plat_key_held(KEY_LEFT) || plat_key_held('A')); right |= free && (plat_key_held(KEY_RIGHT) || plat_key_held('D'));
    if (left || right) { L.mouse = false; L.mouse_x = ui_mouse_x(); }
    else if (in && abs(ui_mouse_x() - L.mouse_x) > S(3)) L.mouse = true;
    if (L.mouse) { L.mouse_x = ui_mouse_x(); ui_cursor(CUR_NONE); }
    advance(right - left, L.mouse && in ? to_field(ui_mouse_x()) : -1, shine);
}

/* ================================================================================== drawing */
static double sx(double x) { return M.x + x * M.zoom; }
static double sy(double y) { return M.y + y * M.zoom; }

typedef struct { u32 *px; int pw; Rect r; int cell; double x, y; float light, white, alpha; } CellJob;
static void cell_row(void *ctx, int band) {
    const CellJob *j = ctx;
    Rect b = L.cell[j->cell].box;
    int y = j->r.y + band, w = L.p.w;
    u32 *out = j->px + (size_t)y * (size_t)j->pw;
    double v = (y + 0.5 - j->y) / M.zoom - 0.5;
    int v0 = (int)floor(v);
    float fy = (float)(v - v0);
    for (int x = j->r.x; x < j->r.x + j->r.w; x++) {
        double u = (x + 0.5 - j->x) / M.zoom - 0.5;
        int u0 = (int)floor(u);
        float fx = (float)(u - u0), sum[3] = {0}, all = 0;
        for (int q = 0; q < 4; q++) {
            int a = u0 + (q & 1), d = v0 + (q >> 1);
            if (a < 0 || d < 0 || a >= b.w || d >= b.h) continue;
            size_t k = (size_t)(b.y + d) * (size_t)w + (size_t)(b.x + a);
            if (L.p.of[k] != j->cell + 1) continue;
            float m = (q & 1 ? fx : 1 - fx) * (q >> 1 ? fy : 1 - fy) * L.p.cover[k] / 255.f;
            u32 c = L.p.cell[k];
            sum[0] += m * (float)(c >> 16 & 255); sum[1] += m * (float)(c >> 8 & 255); sum[2] += m * (float)(c & 255); all += m;
        }
        if (all <= 0.003f) continue;
        float grey = (sum[0] + sum[1] + sum[2]) / (3 * all), a = MIN(all, 1.f) * j->alpha;
        u32 o = out[x], p = 0;
        for (int q = 0; q < 3; q++) {                      /* bleaching takes the colour first, then the light */
            float c = sum[q] / all;
            c = (grey + (c - grey) * j->light) * (0.35f + 0.65f * j->light);
            c += (255 - c) * j->white;
            int shift = 16 - 8 * q;
            c = (float)(o >> shift & 255) * (1 - a) + c * a;
            p |= (u32)CLAMP(c, 0.f, 255.f) << shift;
        }
        out[x] = p;
    }
}
static void draw_cell(Rect clip, int cell, double x, double y, double light, double white, double alpha) {
    int pw;
    u32 *px = ui_pixels(&pw);
    Rect b = L.cell[cell].box;
    CellJob j = { px, pw, rect(0, 0, 0, 0), cell, sx(x), sy(y), (float)light, (float)white, (float)alpha };
    Rect r = rect((int)floor(j.x) - 1, (int)floor(j.y) - 1, (int)ceil(b.w * M.zoom) + 3, (int)ceil(b.h * M.zoom) + 3);
    j.r = rect_and(r, clip);
    if (j.r.w > 0 && j.r.h > 0) parallel_draw(j.r.h, cell_row, &j);
}
/* an upright piece of the objective: round metal, lit from the left */
static void metal(double x, double y0, double y1, double top, double low, Color c, double alpha) {
    int pw;
    u32 *px = ui_pixels(&pw);
    Rect clip = clip_now();
    for (int y = MAX((int)floor(y0), clip.y); y < MIN((int)ceil(y1), clip.y + clip.h); y++) {
        double in = MIN(y + 1, y1) - MAX(y, y0), half = top + (low - top) * CLAMP((y + 0.5 - y0) / MAX(y1 - y0, 1), 0, 1);
        for (int k = MAX((int)floor(x - half), clip.x); k < MIN((int)ceil(x + half), clip.x + clip.w); k++) {
            double cover = CLAMP(half - fabs(k + 0.5 - x) + 0.5, 0, 1) * in * alpha, s = (k + 0.5 - x) / half, d = s + 0.35;
            Color lit = color_mix(color_mix(c, 0xff000000, 0.55 * s * s + 0.18 * (s > 0 ? s : 0)), 0xffffffff, 0.42 * exp(-d * d * 14));
            u32 *o = px + (size_t)y * (size_t)pw + k;
            *o = color_mix(0xff000000 | *o, lit, cover) & 0xffffff;
        }
    }
}
static void draw_objective(double t, double alpha) {
    double x = sx(L.b.x), y = sy(L.b.glass), u = L.p.h * M.zoom / 100, dead = L.state == OVER ? 0.6 : 0;      /* u: a hundredth of the field */
    double shine = L.state == PLAYING && ui_motion ? exp(-(t - L.shone) / 0.07) : 0;
    Color light = color_mix(0xff6fd0ff, 0xff6b727c, dead);
    metal(x, y + 5.6 * u, y + 8.5 * u, 4.0 * u, 4.0 * u, color_mix(0xff8c95a2, 0xff4a4f58, dead), alpha);
    metal(x, y + 3.0 * u, y + 5.6 * u, 3.2 * u, 3.2 * u, color_mix(0xffaab3bf, 0xff555b64, dead), alpha);
    metal(x, y + 1.0 * u, y + 3.0 * u, 1.3 * u, 3.0 * u, color_mix(0xffc4ccd6, 0xff5e646d, dead), alpha);
    metal(x, y + 5.0 * u, y + 5.5 * u, 3.2 * u, 3.2 * u, color_mix(0xff1076bc, 0xff4a4f58, dead), alpha);
    draw_ellipse(x, y + 1.0 * u, 1.3 * u, 0.35 * u, 0, 0, color_alpha(color_mix(light, 0xffffffff, 0.3 + 0.7 * shine), alpha));
    if (shine > 0.02) for (int i = 3; i >= 1; i--) draw_disc(x, y + 0.6 * u, (0.8 + 0.9 * i) * u, color_alpha(light, 0.16 * shine * alpha));
    /* the chances that are left: three lamps on the barrel */
    for (int i = 0; i < BLEACH_CHANCES; i++) {
        bool on = i < L.b.chances;
        draw_disc(x + (i - 1) * 1.7 * u, y + 4.0 * u, 0.62 * u, color_alpha(0xff14181d, alpha));
        draw_disc(x + (i - 1) * 1.7 * u, y + 4.0 * u, 0.46 * u, color_alpha(on ? 0xff35d07a : 0xff3a4049, alpha));
    }
}
void bleach_draw(Rect r, BreakMap m, double alpha, bool open) {
    M = m;
    double t = now();
    Rect field = rect_and(r, rect((int)floor(sx(0)), (int)floor(sy(0)), (int)ceil(L.p.w * m.zoom) + 1, (int)ceil(L.p.h * m.zoom) + 1));
    clip_push(field);
    double u = L.p.h * m.zoom / 100, glass = sy(L.b.glass), x0 = sx(0), x1 = sx(L.p.w);
    /* below the glass it is the microscope's side; the glass reddens where a cell came down */
    double down = L.landed ? CLAMP(1 - (t - L.landed) / 0.7, 0, 1) : 0;
    draw_rect(rect(field.x, (int)glass, field.w, field.y + field.h - (int)glass), color_alpha(0xff0b0d10, 0.82 * alpha));
    draw_rect(rect(field.x, (int)glass, field.w, MAX((int)(0.5 * u), 2)), color_alpha(0xff8fb4cc, 0.5 * alpha));
    if (down > 0) {
        double x = sx(L.land_x), wide = (6 + 10 * (1 - down)) * u;
        for (int i = 0; i < 4; i++) draw_line(MAX(x - wide * (1 - 0.2 * i), x0), glass + 0.25 * u, MIN(x + wide * (1 - 0.2 * i), x1), glass + 0.25 * u, (0.6 + 0.5 * i) * u, color_alpha(0xffff5a52, 0.28 * down * alpha));
    }
    if (L.bare) {
        for (int i = 0; i < L.b.n; i++) {
            const BleachCell *c = &L.b.cell[i];
            int k = L.b.pick[i];
            if (!c->in || c->y > L.p.h || c->y + L.shape[k].h < 0) continue;
            double white = L.struck[k] && ui_motion ? 0.55 * exp(-(t - L.struck[k]) / 0.07) : 0;
            draw_cell(field, k, c->x, c->y, (double)c->left / L.shape[k].hits, white, alpha);
        }
        double length = bleach_ray_length(&L.b);
        for (int i = 0; i < L.b.rays; i++) {
            double x = sx(L.b.ray[i].x), y = sy(L.b.ray[i].y), e = sy(MIN(L.b.ray[i].y + length, L.b.glass));
            draw_line(x, y, x, e, 1.3 * u, color_alpha(0xff3aa8ff, 0.16 * alpha));
            draw_line(x, y, x, e, 0.75 * u, color_alpha(0xff5cc4ff, 0.4 * alpha));
            draw_line(x, y, x, e, 0.32 * u, color_alpha(0xffeaf8ff, alpha));
        }
        for (int i = 0; i < L.sparks; i++) {
            const Spark *s = &L.spark[i];
            double a = 1 - s->age / s->life;
            draw_disc(sx(s->x), sy(s->y), s->size * L.p.h * m.zoom * 2.2, color_alpha(s->color, 0.18 * a * alpha));
            draw_disc(sx(s->x), sy(s->y), s->size * L.p.h * m.zoom, color_alpha(s->color, a * alpha));
        }
    }
    draw_objective(t, alpha);
    clip_pop();
    double line = 2 * ui_scale;
    draw_box(x0 - line / 2, sy(0) - line / 2, x1 + line / 2, sy(L.p.h) + line / 2, line, color_alpha(L.state == OVER ? 0xff7a828e : 0xff1076bc, alpha));
    if (L.state == PLAYING) {
        ui_moving();
        double a = t - L.praise;
        if (L.praise && a < 2.0) {
            char text[64];
            snprintf(text, sizeof text, L.gift ? "Round %d, and one chance back" : "Round %d", L.b.round);
            double in = MIN(a / 0.2, 1) * MIN((2.0 - a) / 0.3, 1);
            int w = text_width(text, FONT_NORMAL) + S(40);
            Rect p = rect(r.x + (r.w - w) / 2, r.y + S(26), w, S(34));
            draw_round(p, S(17), color_alpha(0xe61b1e24, in));
            draw_text_in(p, text, FONT_NORMAL, color_alpha(T.text, in), ALIGN_CENTER);
        }
    } else if (!open) return;
    else if (L.state == READY) break_card(r, 0.5, "Bleach the cells before they land", "Arrow keys or the mouse aim, Space or a click shines. Cells with more spots take more light.", alpha);
    else if (L.state == PAUSED) break_card(r, 0.5, "Paused", "Space goes on, P pauses, Esc goes back to work.", alpha);
    else {
        double a = ui_since(L.over + (ui_motion ? 0.5 : 0), 0.25);
        if (a < 1) ui_moving();
        char title[64], text[96];
        snprintf(title, sizeof title, L.b.score == 1 ? "%d cell bleached" : "%d cells bleached", L.b.score);
        if (L.record) snprintf(text, sizeof text, "Your best so far. Space plays again.");
        else snprintf(text, sizeof text, "Your best is %d. Space plays again.", L.best);
        break_card(r, 0.5, title, text, a * alpha);
    }
}
