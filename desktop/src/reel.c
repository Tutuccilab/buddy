/* reel.c - the images of a run, side by side under the live view: a small picture of each as soon as a step has seen it,
   how far it is (one piece of the bar per step) and its number of cells. After the run a click opens an image. Everything
   comes from the live view (live.c); only drawn for two images or more. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "reel.h"

typedef struct { char name[160]; u32 *pic; int size, done, cells; bool failed, wrong; char counts[400]; double born; } Tile;       /* done: steps of this run; wrong: the running step said that it failed */
static struct {
    Tile *v;
    int n, steps, step, first, at;        /* step: the running one, counted from 0; at: the image it works on, -1: none */
    bool running, by_hand;
    double from;                   /* first pixel of the row that is shown, when the wheel was used */
} K = { .at = -1 };
enum { GAP_X = 6 };

void reel_clear(void) {
    for (int i = 0; i < K.n; i++) free(K.v[i].pic);
    free(K.v);
    memset(&K, 0, sizeof K);
    K.at = -1;
}
void reel_step(int step, int steps, int images, int engine_step) {
    if (step == 0 || steps != K.steps) reel_clear();
    if (images > K.n) {                                    /* (a later step can have more to do than the first) */
        Tile *v = realloc(K.v, sizeof *v * (size_t)images);
        if (!v) return;
        memset(v + K.n, 0, sizeof *v * (size_t)(images - K.n));
        for (int i = K.n; i < images; i++) v[i].cells = -1;
        K.v = v; K.n = images;
    }
    for (int i = 0; i < K.n; i++) K.v[i].wrong = false;
    K.steps = steps; K.step = step; K.first = engine_step - step; K.at = -1; K.running = true; K.by_hand = false;
}
void reel_image(const char *name) {
    if (!K.running || (K.at >= 0 && str_eq(K.v[K.at].name, name))) return;
    if (K.at >= 0) K.v[K.at].done = MAX(K.v[K.at].done, K.step + 1);
    K.at = -1;
    for (int i = 0; i < K.n && K.at < 0; i++) if (str_eq(K.v[i].name, name) || !K.v[i].name[0]) K.at = i;
    if (K.at < 0) return;
    snprintf(K.v[K.at].name, sizeof K.v[K.at].name, "%s", name);
    K.by_hand = false;
}
void reel_failed(const char *text) {                        /* "Spots: <image> failed: why" */
    for (int i = 0; K.running && i < K.n; i++) {
        char *what = str_fmt(": %s failed: ", K.v[i].name);
        if (K.v[i].name[0] && strstr(text, what)) K.v[i].wrong = true;
        mem_free(what);
    }
}
void reel_end(int engine_step, bool stopped_short) {
    for (int i = 0; i < K.n; i++) {
        Tile *t = &K.v[i];
        if (!t->name[0]) continue;
        /* as it says on disk: an image can have failed, or the run was stopped before it. Reassigning spots leaves no such mark there */
        bool there = !t->wrong && (engine_step == STEP_REASSIGN ? t->done > K.step || (i == K.at && !stopped_short) : review_stage_of(t->name) > engine_step);
        if (t->wrong) t->done = MAX(t->done, K.step + 1);
        t->failed = !there && t->done > K.step;
        t->done = there ? MAX(t->done, K.step + 1) : MIN(t->done, K.step);
    }
    K.running = false; K.at = -1;
}
int reel_size(void) { return K.running && K.at >= 0 && K.n > 1 ? S(52) : 0; }
void reel_picture(u32 *pic, int size, int cells, const char *counts) {
    if (K.at < 0) { free(pic); return; }
    Tile *t = &K.v[K.at];
    if (!t->pic) t->born = now();
    free(t->pic);
    t->pic = pic; t->size = size; t->cells = cells;
    snprintf(t->counts, sizeof t->counts, "%s", counts);
}
int reel_height(void) { return K.n > 1 ? S(86) : 0; }
void reel_draw(Rect r) {
    int side = S(52), pitch = side + S(GAP_X), whole = K.n * pitch - S(GAP_X), pw, shown = -1;
    if (K.n < 2 || r.w < pitch) return;
    u32 *px = ui_pixels(&pw);
    const char *open = review_result_name();
    for (int i = 0; open && i < K.n; i++) if (str_eq(K.v[i].name, open)) shown = i;
    int middle = K.running ? K.at : shown;
    double most = MAX(whole - r.w, 0), want = middle >= 0 ? CLAMP(middle * pitch + side / 2.0 - r.w / 2.0, 0, most) : K.from;
    static int last = -1;
    if (middle != last) { K.by_hand = false; last = middle; }
    if (most > 0 && ui_hovered(r) && ui_wheel() != 0) { K.by_hand = true; K.from = CLAMP(K.from - ui_wheel() * pitch * 2, 0, most); ui_use_wheel(); }
    if (!K.by_hand) K.from = CLAMP(want, 0, most);
    int x0 = r.x + (whole < r.w ? 0 : -(int)ui_ease(ui_id("reel"), K.from, 0.35));
    clip_push(r);
    Rect clip = clip_now();
    for (int i = 0; i < K.n; i++) {
        Tile *t = &K.v[i];
        Rect at = rect(x0 + i * pitch, r.y + S(4), side, side);
        if (at.x + at.w <= r.x || at.x >= r.x + r.w) continue;
        bool busy = K.running && i == K.at, can = !K.running && t->name[0] && open, over = ui_hovered(rect_and(rect(at.x, at.y, at.w, r.h - S(4)), r));
        draw_round(at, S(4), T.panel);
        if (t->pic) {
            Rect c = rect_and(at, clip);
            u32 a = (u32)(256 * ui_smooth(ui_since(t->born, 0.5)));
            for (int y = c.y; y < c.y + c.h; y++) for (int x = c.x; x < c.x + c.w; x++) {
                u32 p = t->pic[(size_t)((y - at.y) * t->size / side) * (size_t)t->size + (size_t)((x - at.x) * t->size / side)], *q = &px[(size_t)y * (size_t)pw + (size_t)x];
                *q = (((p & 0xff00ff) * a + (*q & 0xff00ff) * (256 - a)) >> 8 & 0xff00ff) | (((p & 0xff00) * a + (*q & 0xff00) * (256 - a)) >> 8 & 0xff00);
            }
        } else {
            char n[16];
            snprintf(n, sizeof n, "%d", i + 1);
            draw_text_in(at, n, FONT_NORMAL, T.text_off, ALIGN_CENTER);
        }
        if (busy || i == shown) draw_round_frame(rect_inset(at, -S(2)), S(5), S(2), busy ? T.accent_hover : 0xffffffff);
        else if (over && can) draw_round_frame(rect_inset(at, -S(1)), S(5), S(1), T.text_dim);
        /* one piece per step */
        ui_push_id("reel tile", i);
        int part = (side - (K.steps - 1) * S(2)) / MAX(K.steps, 1);
        for (int s = 0; s < K.steps; s++) {
            Rect b = rect(at.x + s * (part + S(2)), at.y + side + S(5), part, S(3));
            double full = ui_ease(ui_id("done") + (Id)s * 7919u, s < t->done ? 1 : 0, 0.3);
            draw_round(b, S(1), T.border);
            if (t->failed && s == t->done) draw_round(b, S(1), T.error);
            else if (full > 0) draw_round(rect(b.x, b.y, MAX((int)(b.w * full), S(2)), b.h), S(1), T.ok);
            else if (busy && s == K.step) {
                double p = ui_motion ? 0.5 + 0.5 * sin(ui_time() * 4) : 1;
                draw_round(b, S(1), color_alpha(T.accent_hover, 0.35 + 0.65 * p));
            }
        }
        ui_pop_id();
        char text[640];
        if (t->cells >= 0) snprintf(text, sizeof text, "%d cells", t->cells); else text[0] = 0;
        draw_text_in(rect(at.x - S(3), at.y + side + S(10), side + S(6), S(16)), text, FONT_SMALL, i == shown || busy ? T.text : T.text_dim, ALIGN_CENTER);
        if (over && t->name[0]) {
            int at_text = snprintf(text, sizeof text, "%s%s%s", t->name, t->counts[0] ? ": " : "", t->counts);
            for (int s = 0; s < K.steps && at_text < (int)sizeof text - 120; s++) {          /* what each piece of the bar says */
                static const char *const names[] = { "Read images", "Segment cells + nuclei", "Spots + buds + counts", "Reassign spots" };
                at_text += snprintf(text + at_text, sizeof text - (size_t)at_text, "\n%s: %s", names[CLAMP(K.first + s, 0, COUNT(names) - 1)],
                                    t->failed && s == t->done ? "failed, see the log (red)" : s < t->done ? "done (green)" : busy && s == K.step ? "working on it now (blue)" : "still to do (gray)");
            }
            if (can && i != shown) snprintf(text + at_text, sizeof text - (size_t)at_text, "\nClick to show it");
            ui_tooltip_now(text);
            if (can && i != shown) { ui_cursor(CUR_HAND); if (ui_mouse_pressed(0)) review_go(t->name); }
        }
    }
    clip_pop();
    /* more images than fit: the ends fade */
    if (whole > r.w) for (int k = 0; k < S(18); k++) {
        double f = 1 - (double)k / S(18);
        if (K.from > 1) draw_rect(rect(r.x + k, r.y, 1, r.h), color_alpha(T.canvas, f));
        if (K.from < most - 1) draw_rect(rect(r.x + r.w - 1 - k, r.y, 1, r.h), color_alpha(T.canvas, f));
    }
}
