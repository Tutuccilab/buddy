/* live.c - the picture in the middle of the window while the steps of the pipeline run: the image the step works on, with
   everything it finds as soon as it is found. Channels fade in, cells light up from left to right, cells that the
   clean-up takes out fade away, spots pop up in the colour of their channel, the masks slide to where the alignment puts
   them. What it shows comes from the step itself (EnginePreview, engine.h), made small; it is only looked at here, never
   written. What does not change is drawn once and kept, so that the analysis keeps the processor. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "cells.h"
#include "reel.h"

enum { MOST_CHANNELS = 16 };
typedef struct { char name[64]; Color color; bool dic; u8 *pic; double born; float *xy; int spots; double spots_born; } Channel;
typedef struct {
    i32 *map, *gone;               /* gone: what was there before and is not any more (cells taken out by the clean-up) */
    int top, n;                    /* highest label; how many the step counts */
    float *delay;                  /* per label: seconds after `born` at which it lights up; < 0: it was there already */
    Color *color;
    double born, gone_born;
} Masks;
static struct {
    char image[160], what[300], summary[600];
    bool on, running, stale, bad;
    EngineStep step;
    int done_images;
    double since;                  /* when the present job of the step started */
    int w, h, px;                  /* size of the small picture; one of its pixels is px x px of the image */
    Channel ch[MOST_CHANNELS];
    int channels, focus;           /* focus: the channel the step works on (bright), -1: all alike */
    Masks cells, nuclei;
    u8 *buds; int pairs; double buds_born;
    double dy, dx, shift_born; bool shifted;
    bool new_thumb; double thumb_time;     /* the small picture in the row of images is to be made again */
    double until;                  /* something fades or moves until then */
    u32 *comp;
    u32 *kept; Rect kept_at; bool kept_ok, kept_moves; double kept_time;                 /* the finished picture as it is in the window */
    u32 *before; Rect before_at; double changed;                                         /* the canvas with the image before: the next one fades in over it */
    Rect at, in;                   /* where the picture lies, and the canvas around it */
} L;

static void thumb(void);
static void masks_free(Masks *m) { free(m->map); free(m->gone); free(m->delay); free(m->color); memset(m, 0, sizeof *m); }
static void forget_picture(void) {
    for (int i = 0; i < L.channels; i++) { free(L.ch[i].pic); free(L.ch[i].xy); }
    memset(L.ch, 0, sizeof L.ch);
    masks_free(&L.cells); masks_free(&L.nuclei);
    free(L.buds); free(L.comp); free(L.before);
    L.before = L.kept; L.before_at = L.kept_at; L.changed = 0;
    L.buds = NULL; L.comp = L.kept = NULL;
    L.channels = 0; L.focus = -1; L.w = L.h = 0; L.shifted = false; L.dy = L.dx = 0; L.kept_ok = false; L.pairs = -1; L.stale = false;
}
void live_clear(void) { if (L.on) { forget_picture(); free(L.before); L.before = NULL; L.on = false; } }
void live_start(void) {
    L.on = L.running = L.stale = true; L.bad = false;
    L.focus = -1;
    L.image[0] = L.what[0] = L.summary[0] = 0;
    L.since = now();
}
void live_event(const EngineEvent *e) {
    if (!L.on) return;
    L.step = e->step;
    if (e->kind == ENGINE_DETAIL) {
        const char *colon = strstr(e->text, ": ");
        snprintf(L.what, sizeof L.what, "%s", colon ? colon + 2 : e->text);
        L.since = now();
    } else if (e->kind == ENGINE_WAITING) { snprintf(L.what, sizeof L.what, "%s", e->text); L.since = now(); }
    else if (e->kind == ENGINE_PROGRESS) L.done_images = e->done;
    else if (e->kind == ENGINE_FINISHED) {
        if (L.new_thumb) thumb();
        L.running = false; L.bad = e->failed != 0;
        snprintf(L.summary, sizeof L.summary, "%s", e->text);
        L.focus = -1;
        L.since = now(); L.until = MAX(L.until, now() + 0.8); L.kept_ok = false;
    }
}

static inline void over(int *a, Color c, int alpha) {      /* alpha: 0..256 */
    a[0] += (((int)(c >> 16 & 255) - a[0]) * alpha) >> 8; a[1] += (((int)(c >> 8 & 255) - a[1]) * alpha) >> 8; a[2] += (((int)(c & 255) - a[2]) * alpha) >> 8;
}
/* the image at work as a small picture, with what is known of it: all at its end state, whatever still moves in the large one */
static void thumb(void) {
    int size = reel_size(), counted = 0;
    L.new_thumb = false; L.thumb_time = now();
    if (!size || !L.w) return;
    u32 *pic = malloc(sizeof(u32) * (size_t)size * (size_t)size);
    if (!pic) return;
    double k = (double)MIN(L.w, L.h) / size, left = (L.w - k * size) / 2, up = (L.h - k * size) / 2;
    for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
        int x0 = CLAMP((int)(left + x * k), 0, L.w - 1), x1 = CLAMP((int)(left + (x + 1) * k), x0 + 1, L.w), y0 = CLAMP((int)(up + y * k), 0, L.h - 1), y1 = CLAMP((int)(up + (y + 1) * k), y0 + 1, L.h);
        double c[3] = { 0 }, light = 1.0 / (255.0 * (x1 - x0) * (y1 - y0));
        bool colours = false;
        for (int i = 0; i < L.channels; i++) if (!L.ch[i].dic && L.ch[i].pic) colours = true;
        for (int i = 0; i < L.channels; i++) {
            const Channel *h = &L.ch[i];
            if (!h->pic) continue;
            int sum = 0;
            for (int b = y0; b < y1; b++) for (int a = x0; a < x1; a++) sum += h->pic[(size_t)b * (size_t)L.w + (size_t)a];
            double v = sum * light * (h->dic ? colours ? 0.45 : 0.85 : 0.9);
            for (int q = 0; q < 3; q++) c[q] += v * (h->dic ? 255 : h->color >> (16 - 8 * q) & 255);
        }
        int a[3] = { MIN((int)c[0], 255), MIN((int)c[1], 255), MIN((int)c[2], 255) };
        i32 cell = L.cells.map ? L.cells.map[(size_t)((y0 + y1) / 2) * (size_t)L.w + (size_t)((x0 + x1) / 2)] : 0;
        if (cell > 0) over(a, L.cells.color[cell], 90);
        pic[y * size + x] = (u32)a[0] << 16 | (u32)a[1] << 8 | (u32)a[2];
    }
    char text[400] = "";
    if (L.cells.map) counted += snprintf(text, sizeof text, "%d cells", L.cells.n);
    if (L.buds) counted += snprintf(text + counted, sizeof text - (size_t)counted, ", %d with a bud", L.pairs);
    for (int i = 0; i < L.channels && counted < 300; i++) if (L.ch[i].xy) counted += snprintf(text + counted, sizeof text - (size_t)counted, "%s%s %d spots", counted ? ", " : "", L.ch[i].name, L.ch[i].spots);
    reel_picture(pic, size, L.cells.map ? L.cells.n : -1, text);
}

/* ---- what the step hands over ---- */
static Color channel_color(const char *colormap) {
    if (str_eq(colormap, "blue")) return 0xff3f6bff;       /* pure blue is hardly seen on a dark window */
    return viewer_colormap_color(viewer_colormap(colormap));
}
static Channel *channel(const char *name, const char *colormap) {
    for (int i = 0; i < L.channels; i++) if (str_eq(L.ch[i].name, name)) return &L.ch[i];
    if (L.channels == MOST_CHANNELS) return NULL;
    Channel *c = &L.ch[L.channels++];
    snprintf(c->name, sizeof c->name, "%s", name);
    c->dic = str_eq(name, "DIC");
    /* two channels with one colour in the config: the later one gets another, as in the viewer */
    const char *wanted[MOST_CHANNELS + 1], *out[MOST_CHANNELS + 1];
    static char used[MOST_CHANNELS][32];
    int n = 0, at = L.channels - 1;
    snprintf(used[at], sizeof used[at], "%s", colormap && *colormap ? colormap : "gray");
    for (int i = 0; i <= at; i++) if (!L.ch[i].dic && !str_eq(L.ch[i].name, "DAPI")) wanted[n++] = used[i];
    c->color = channel_color(used[at]);
    if (n && !c->dic && !str_eq(name, "DAPI")) { viewer_distinct_colormaps(wanted, n, out); c->color = channel_color(out[n - 1]); }
    return c;
}
/* the first picture sets the size; masks of an aligned image can be a little larger and coarser */
static bool same_grid(const EnginePreview *p) { return p->w == L.w && p->h == L.h && p->step == L.px; }
static void *on_grid(const EnginePreview *p, const void *from, size_t size) {
    char *to = calloc((size_t)L.w * (size_t)L.h + 1, size);
    if (to && from) for (int y = 0; y < L.h; y++) for (int x = 0; x < L.w; x++) {
        int sy = same_grid(p) ? y : y * L.px / p->step, sx = same_grid(p) ? x : x * L.px / p->step;
        if (sy < p->h && sx < p->w) memcpy(to + ((size_t)y * (size_t)L.w + (size_t)x) * size, (const char *)from + ((size_t)sy * (size_t)p->w + (size_t)sx) * size, size);
    }
    return to;
}
static void take_masks(Masks *m, const EnginePreview *p) {
    size_t n = (size_t)L.w * (size_t)L.h;
    i32 *map = on_grid(p, p->labels, sizeof(i32));
    if (!map) return;
    int top = 0;
    for (size_t i = 0; i < n; i++) top = MAX(top, map[i]);
    float *delay = malloc(sizeof(float) * ((size_t)top + 1));
    Color *color = malloc(sizeof(Color) * ((size_t)top + 1));
    if (!delay || !color) { free(map); free(delay); free(color); return; }
    for (int i = 0; i <= top; i++) { delay[i] = -2; color[i] = viewer_label_color(i); }
    double t = now();
    /* from left to right; a cell that was there before keeps its colour and stays lit */
    for (int x = 0; x < L.w; x++) for (int y = 0; y < L.h; y++) {
        size_t i = (size_t)y * (size_t)L.w + (size_t)x;
        i32 k = map[i];
        if (k > 0 && delay[k] < -1.5f) delay[k] = (float)(0.9 * x / L.w);
        if (k > 0 && m->map && m->map[i] > 0 && delay[k] >= 0) { delay[k] = -1; color[k] = m->color[m->map[i]]; }
    }
    free(m->gone); m->gone = NULL;
    if (m->map) {
        bool *stays = calloc((size_t)m->top + 1, 1), any = false;
        if (stays) for (size_t i = 0; i < n; i++) if (m->map[i] > 0 && map[i]) stays[m->map[i]] = true;
        if (stays) for (size_t i = 0; i < n; i++) {
            if (m->map[i] > 0 && stays[m->map[i]]) m->map[i] = 0;
            any |= m->map[i] > 0;
        }
        free(stays);
        if (any) { m->gone = m->map; m->gone_born = t; } else free(m->map);
    }
    free(m->delay); free(m->color);
    m->map = map; m->delay = delay; m->color = color; m->top = top; m->n = p->n; m->born = t;
    L.until = MAX(L.until, t + 1.4);
}
void live_take(EnginePreview *p) {
    double t = now();
    if (!L.on || cancel_requested) { engine_preview_free(p); return; }
    L.kept_ok = false;
    ui_refresh();
    if (p->kind == PREVIEW_IMAGE) { if (L.new_thumb) thumb(); reel_image(p->image); snprintf(L.image, sizeof L.image, "%s", p->image); L.stale = true; engine_preview_free(p); return; }
    if (p->w > 0 && p->h > 0) pipeline_image_size((double)(p->w * p->step) * (p->h * p->step) / 1e6);
    if (L.stale) forget_picture();                         /* the image before stays until there is something of the next one */
    if (!L.w && p->kind == PREVIEW_PICTURE && p->w > 0 && p->h > 0) {
        L.w = p->w; L.h = p->h; L.px = p->step;
        L.comp = calloc((size_t)L.w * (size_t)L.h, sizeof(u32));
        if (!L.comp) L.w = L.h = 0;
        L.changed = t; L.until = MAX(L.until, t + 0.5);
    }
    if (!L.w) { engine_preview_free(p); return; }
    switch (p->kind) {
    case PREVIEW_PICTURE: {
        Channel *c = channel(p->name, p->colormap);
        if (!c) break;
        free(c->pic);
        c->pic = on_grid(p, p->pic, 1);
        /* channels that come together fade in one after the other */
        double last = 0;
        for (int i = 0; i < L.channels; i++) last = MAX(last, &L.ch[i] == c ? 0 : L.ch[i].born);
        if (!c->born) c->born = c->dic || L.step == STEP_SPOTS ? t : MAX(t, last + 0.45);
        L.focus = L.step == STEP_READ || c->dic ? -1 : (int)(c - L.ch);
        L.until = MAX(L.until, c->born + 0.9);
        break;
    }
    case PREVIEW_CELLS: take_masks(&L.cells, p); break;
    case PREVIEW_NUCLEI: take_masks(&L.nuclei, p); break;
    case PREVIEW_SPOTS: {
        Channel *c = channel(p->name, "gray");
        if (!c) break;
        free(c->xy);
        c->xy = p->xy; p->xy = NULL;
        if (p->step != L.px) for (int i = 0; i < 2 * p->n; i++) c->xy[i] *= (float)p->step / (float)L.px;
        c->spots = p->n; c->spots_born = t;
        L.focus = (int)(c - L.ch);
        L.until = MAX(L.until, t + 1.4);
        break;
    }
    case PREVIEW_SHIFT:
        L.dy = p->dy * p->step / L.px; L.dx = p->dx * p->step / L.px;
        L.shifted = true; L.shift_born = t; L.focus = -1;
        L.until = MAX(L.until, t + 1.3);
        break;
    case PREVIEW_BUDS: {
        i32 *b = on_grid(p, p->labels, sizeof(i32));
        size_t n = (size_t)L.w * (size_t)L.h;
        free(L.buds);
        L.buds = malloc(n + 1);
        if (b && L.buds) for (size_t i = 0; i < n; i++) L.buds[i] = b[i] != 0;
        free(b);
        L.pairs = p->n; L.cells.n = p->cells; L.buds_born = t;
        L.until = MAX(L.until, t + 1.1);
        break;
    }
    default: break;
    }
    L.new_thumb = true;
    engine_preview_free(p);
}

/* ---- drawing ---- */
typedef struct { const i32 *map; const Color *color; u16 *tint, *line; } Shown;      /* per label: strength of its face and its outline */
static Shown lit(const Masks *m, double face) {
    Shown s = { m->map, m->color, NULL, NULL };
    if (!m->map) return s;
    s.tint = malloc(sizeof(u16) * ((size_t)m->top + 1)); s.line = malloc(sizeof(u16) * ((size_t)m->top + 1));
    if (!s.tint || !s.line) { s.map = NULL; return s; }
    for (int k = 0; k <= m->top; k++) {
        double t = m->delay[k] < 0 ? 1 : ui_since(m->born + m->delay[k], 0.45);
        s.tint[k] = (u16)(256 * (face * ui_smooth(t) + 0.55 * (1 - t) * MIN(t * 6, 1)));       /* a short flash, then a quiet tint */
        s.line[k] = (u16)(230 * MIN(t * 4, 1));
    }
    return s;
}
static inline void mask_pixel(int *a, const Shown *s, int x, int y) {
    if (!s->map || x < 0 || y < 0 || x >= L.w || y >= L.h) return;
    size_t i = (size_t)y * (size_t)L.w + (size_t)x;
    i32 k = s->map[i];
    if (k <= 0) return;
    bool edge = (x > 0 && s->map[i - 1] != k) || (x + 1 < L.w && s->map[i + 1] != k) || (y > 0 && s->map[i - (size_t)L.w] != k) || (y + 1 < L.h && s->map[i + (size_t)L.w] != k);
    over(a, s->color[k], edge ? s->line[k] : s->tint[k]);
}
enum { ROWS = 32 };                                        /* the work of one core at a time */
typedef struct {
    const Shown *cells, *nuclei;
    int sy, sx, n, gone, bud;
    const u8 *dic_pic; const u32 *dic_tab;
    const u8 *pic[MOST_CHANNELS]; const u32 *tab[MOST_CHANNELS];
} Compose;
static void compose_rows(void *ctx, int part) {
    const Compose *j = ctx;
    for (int y = part * ROWS; y < MIN((part + 1) * ROWS, L.h); y++) for (int x = 0; x < L.w; x++) {
        size_t i = (size_t)y * (size_t)L.w + (size_t)x;
        int a[3], my = y - j->sy, mx = x - j->sx;
        bool there = my >= 0 && mx >= 0 && my < L.h && mx < L.w;
        size_t m = there ? (size_t)my * (size_t)L.w + (size_t)mx : 0;
        u32 sum = there && j->dic_pic ? j->dic_tab[j->dic_pic[m]] : 0;
        for (int k = 0; k < j->n; k++) sum += j->tab[k][j->pic[k][i]];
        a[0] = MIN((int)(sum >> 20) * 2, 255); a[1] = MIN((int)(sum >> 10 & 1023) * 2, 255); a[2] = MIN((int)(sum & 1023) * 2, 255);
        mask_pixel(a, j->cells, mx, my);
        mask_pixel(a, j->nuclei, mx, my);
        if (j->gone && there && L.cells.gone[m] > 0) over(a, T.error, j->gone);
        if (j->bud && L.buds[i]) over(a, 0xffff3b30, j->bud);
        L.comp[i] = (u32)a[0] << 16 | (u32)a[1] << 8 | (u32)a[2];
    }
}
static void compose(void) {
    double strong[MOST_CHANNELS], move = L.shifted ? ui_smooth(ui_since(L.shift_born + 0.2, 0.9)) : 0;
    bool fluorescence = false;
    for (int i = 0; i < L.channels; i++) {
        Channel *c = &L.ch[i];
        if (!c->dic && c->pic && ui_time() >= c->born) fluorescence = true;
        strong[i] = 0;
        if (!c->pic) continue;
        double want = c->dic ? 0 : L.focus < 0 ? (L.cells.map ? 0.55 : 0.8) : L.focus == i ? 1 : 0.18;
        ui_push_id("live channel", i);
        strong[i] = ui_ease(ui_id(c->name), want, 0.6) * ui_smooth(ui_since(c->born, 0.7));
        ui_pop_id();
    }
    double dic = ui_ease(ui_id("live DIC"), fluorescence ? 0.38 : 0.8, 0.6);
    for (int i = 0; i < L.channels; i++) if (L.ch[i].dic) strong[i] = dic * ui_smooth(ui_since(L.ch[i].born, 0.7));
    Shown cells = lit(&L.cells, 0.14), nuclei = lit(&L.nuclei, 0.3);
    int gone = L.cells.gone ? (int)(200 * (1 - ui_smooth(ui_since(L.cells.gone_born, 1.1)))) : 0;
    double b = L.buds ? ui_since(L.buds_born, 0.9) : 0;
    int bud = (int)(256 * (0.45 * ui_smooth(b) + 0.4 * (b < 1 ? sin(b * 3.14159) : 0)));
    int sy = (int)floor(L.dy * move + 0.5), sx = (int)floor(L.dx * move + 0.5);
    /* every channel as a table: the colour of each of its 256 brightnesses, three numbers packed in one */
    static u32 table[MOST_CHANNELS][256];
    const u8 *pic[MOST_CHANNELS] = { 0 }, *dic_pic = NULL;
    const u32 *tab[MOST_CHANNELS] = { 0 }, *dic_tab = NULL;
    int n = 0;
    for (int k = 0; k < L.channels; k++) {
        const Channel *c = &L.ch[k];
        if (!c->pic || strong[k] <= 0) continue;
        u32 r = c->dic ? 255 : c->color >> 16 & 255, g = c->dic ? 255 : c->color >> 8 & 255, b = c->dic ? 255 : c->color & 255;
        for (int v = 0; v < 256; v++) { u32 s = (u32)(v * strong[k]); table[k][v] = (r * s >> 9) << 20 | (g * s >> 9) << 10 | b * s >> 9; }     /* halves: seven channels fit in 10 bits */
        if (c->dic) { dic_pic = c->pic; dic_tab = table[k]; } else { pic[n] = c->pic; tab[n++] = table[k]; }
    }
    n = MIN(n, 7);
    Compose j = { &cells, &nuclei, sy, sx, n, gone, bud, dic_pic, dic_tab, { 0 }, { 0 } };
    memcpy(j.pic, pic, sizeof j.pic); memcpy(j.tab, tab, sizeof j.tab);
    parallel_draw((L.h + ROWS - 1) / ROWS, compose_rows, &j);
    free(cells.tint); free(cells.line); free(nuclei.tint); free(nuclei.line);
}
typedef struct { Rect at, c; double ky; const int *from; u32 *px; int pw; } Stretch;
static void stretch_rows(void *ctx, int part) {
    const Stretch *j = ctx;
    Rect at = j->at, c = j->c;
    double ky = j->ky;
    const int *from = j->from;
    u32 *px = j->px;
    int pw = j->pw;
    for (int y = c.y + part * ROWS; y < MIN(c.y + (part + 1) * ROWS, c.y + c.h); y++) {
        double fy = CLAMP((y - at.y + 0.5) * ky - 0.5, 0, L.h - 1.001);
        int y0 = MAX((int)fy, 0);
        u32 wy = (u32)((fy - y0) * 256);
        const u32 *p = L.comp + (size_t)y0 * (size_t)L.w, *q = y0 + 1 < L.h ? p + L.w : p;
        for (int x = c.x; x < c.x + c.w; x++) {
            int x0 = from[2 * (x - c.x)], x1 = MIN(x0 + 1, L.w - 1);
            u32 wx = (u32)from[2 * (x - c.x) + 1], ix = 256 - wx, iy = 256 - wy;
            u32 trb = ((p[x0] & 0xff00ff) * ix + (p[x1] & 0xff00ff) * wx) >> 8 & 0xff00ff, tg = ((p[x0] & 0xff00) * ix + (p[x1] & 0xff00) * wx) >> 8 & 0xff00;
            u32 brb = ((q[x0] & 0xff00ff) * ix + (q[x1] & 0xff00ff) * wx) >> 8 & 0xff00ff, bg = ((q[x0] & 0xff00) * ix + (q[x1] & 0xff00) * wx) >> 8 & 0xff00;
            px[(size_t)y * (size_t)pw + (size_t)x] = ((trb * iy + brb * wy) >> 8 & 0xff00ff) | ((tg * iy + bg * wy) >> 8 & 0xff00);
        }
    }
}
static void stretch(Rect at) {                             /* comp into the window, smoothly enlarged or made smaller */
    int pw;
    u32 *px = ui_pixels(&pw);
    Rect c = rect_and(at, clip_now());
    double kx = (double)L.w / at.w, ky = (double)L.h / at.h;
    int *from = malloc(sizeof(int) * 2 * (size_t)MAX(c.w, 1));          /* per column: the pixel left of it, and how far beyond (0..255) */
    if (!from) return;
    for (int x = 0; x < c.w; x++) {
        double fx = CLAMP((c.x + x - at.x + 0.5) * kx - 0.5, 0, L.w - 1.001);
        from[2 * x] = (int)fx; from[2 * x + 1] = (int)((fx - (int)fx) * 256);
    }
    Stretch j = { at, c, ky, from, px, pw };
    parallel_draw((c.h + ROWS - 1) / ROWS, stretch_rows, &j);
    free(from);
}
static void draw_spots(Rect at) {
    double k = (double)at.w / L.w, rad = CLAMP(3.2 * k / L.px, 0.9, 1.6) * ui_scale;           /* on a whole field the cells are small, and so are the dots */
    for (int i = 0; i < L.channels; i++) {
        Channel *c = &L.ch[i];
        if (!c->xy) continue;
        double age = ui_time() - c->spots_born;
        bool settled = ui_since(c->spots_born, 1.3) >= 1;
        Color light = color_mix(c->color, 0xffffffff, 0.35);
        for (int s = 0; s < c->spots; s++) {
            double x = at.x + c->xy[2 * s] * k, y = at.y + c->xy[2 * s + 1] * k, t = 1;
            if (!settled) {
                t = (age - ((u32)s * 2654435761u >> 16) / 65536.0 * 0.85) / 0.4;
                if (t <= 0) continue;
                if (t < 1) draw_ring(x, y, (3 + 9 * ui_smooth(t)) * ui_scale, MAX(1.2 * ui_scale, 1), color_alpha(light, 0.8 * (1 - t)));
            }
            draw_disc(x, y, rad * (t < 1 ? ui_spring(t) : 1), light);
        }
    }
}

/* ---- the lines under the picture ---- */
static void chip(Rect *row, const char *id, Color dot, const char *text) {
    int w = text_width(text, FONT_NORMAL) + S(28);
    if (w > row->w) return;
    double t = ui_smooth(ui_ease(ui_id(id), 1, 0.35));
    Rect c = cut_left(row, w);
    draw_round(c, S(11), color_alpha(T.panel_alt, t));
    draw_disc(c.x + S(12), c.y + c.h / 2.0, 3.6 * ui_scale, color_alpha(dot, t));
    draw_text_in(rect(c.x + S(20), c.y, c.w - S(22), c.h), text, FONT_NORMAL, color_alpha(T.text, t), ALIGN_LEFT);
    cut_left(row, S(6));
}
static int nuclei_of(const Viewer *v) {                    /* of the image in view; counted once */
    static long of = -1;
    static int n;
    if (of == v->emptied) return n;
    of = v->emptied; n = -1;
    for (int k = 0; k < v->layers.n; k++) {
        const Layer *l = v->layers.v[k];
        if (l->kind != LAYER_LABELS || !str_eq(l->name, "DAPI masks") || l->data.type != I32) continue;
        size_t all = arr_count(l->data);
        const i32 *m = l->data.p;
        i32 top = 0;
        for (size_t i = 0; i < all; i++) top = MAX(top, m[i]);
        u8 *seen = calloc((size_t)top + 1, 1);
        n = 0;
        if (seen) for (size_t i = 0; i < all; i++) if (m[i] > 0 && !seen[m[i]]) { seen[m[i]] = 1; n++; }
        free(seen);
    }
    return n;
}
static void caption(Rect r) {
    char text[700];
    Rect line = cut_top(&r, S(26));
    if (!L.running && L.step >= STEP_SPOTS && !L.bad) {
        Rect b = cut_right(&line, S(150));
        if (ui_button(b, "Check and correct", UI_PRIMARY)) pipeline_open_review();
        ui_tooltip(b, "Open the results in Correct images (step 4)");
        cut_right(&line, S(10));
    }
    if (!L.running) review_result_browse(&line);
    Rect icon = cut_left(&line, S(28));
    double cx = icon.x + S(10), cy = icon.y + icon.h / 2.0;
    if (L.running) ui_spinner(cx, cy, 6.5 * ui_scale, T.accent_hover);
    else {
        draw_disc(cx, cy, 8 * ui_scale, L.bad ? T.error : T.ok);
        if (L.bad) draw_line(cx, cy - 4 * ui_scale, cx, cy + 3 * ui_scale, 2 * ui_scale, 0xff101215);
        else ui_tick(cx, cy, 14 * ui_scale, ui_since(L.since, 0.4), 0xff101215);
    }
    if (L.running) {
        int s = (int)(now() - L.since);
        if (s >= 2) { snprintf(text, sizeof text, "%d s", s); draw_text_in(cut_right(&line, S(60)), text, FONT_NORMAL, T.text_dim, ALIGN_RIGHT); }
        if (L.image[0]) {
            int w = MIN(text_width(L.image, FONT_NORMAL | FONT_BOLD) + S(12), line.w / 2);
            draw_text_in(cut_left(&line, w), L.image, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
        }
        draw_text_in(line, L.what[0] ? L.what : "starting\xe2\x80\xa6", FONT_NORMAL, T.text_dim, ALIGN_LEFT);
    } else draw_text_in(line, L.summary, FONT_NORMAL, L.bad ? T.error : T.text, ALIGN_LEFT);
    cut_top(&r, S(6));
    line = cut_top(&r, S(24));
    ui_push_id(L.image, L.step);
    /* the counts are those of the image in view */
    const Viewer *v = A.viewer;
    bool result = !L.running && review_shows_result();
    const Cells *cs = result ? cells_of_view(A.viewer) : NULL;
    int n_cells = L.cells.map ? L.cells.n : -1, n_nuclei = L.nuclei.map ? L.nuclei.n : -1, n_pairs = L.buds ? L.pairs : -1;
    if (result) {
        if (n_pairs >= 0) { n_pairs = 0; for (int i = 0; cs && i < cs->n; i++) n_pairs += cs->v[i].bud_area > 0; }
        if (n_cells >= 0) n_cells = cs ? cs->n : -1;
        if (n_nuclei >= 0) n_nuclei = nuclei_of(v);
    }
    if (n_cells >= 0) { snprintf(text, sizeof text, "%d cells", n_cells); chip(&line, "cells", 0xff58c7f3, text); }
    if (n_nuclei >= 0) { snprintf(text, sizeof text, "%d nuclei", n_nuclei); chip(&line, "nuclei", 0xfff2a654, text); }
    if (n_pairs >= 0) { snprintf(text, sizeof text, "%d with a bud", n_pairs); chip(&line, "pairs", 0xffff3b30, text); }
    for (int i = 0; i < L.channels; i++) {
        const Channel *c = &L.ch[i];
        if (c->dic || ui_time() < c->born) continue;
        int spots = c->xy ? c->spots : -1;
        for (int k = 0; result && spots >= 0 && k < v->layers.n; k++) {
            const Layer *l = v->layers.v[k];
            if (l->kind == LAYER_POINTS && str_eq(l->channel, c->name) && strstr(l->name, "spots detected")) { spots = l->points.n; break; }
        }
        if (spots >= 0) snprintf(text, sizeof text, "%s  %d spots", c->name, spots); else snprintf(text, sizeof text, "%s", c->name);
        ui_push_id("chip", i);
        chip(&line, "channel", c->color, text);
        ui_pop_id();
    }
    ui_pop_id();
}

static void keep(Rect r) {                                 /* the canvas as it is now */
    int pw;
    const u32 *px = ui_pixels(&pw);
    if (!L.kept || r.w * r.h != L.kept_at.w * L.kept_at.h) {
        free(L.kept);
        L.kept = malloc(sizeof(u32) * (size_t)r.w * (size_t)r.h);
        if (!L.kept) { L.kept_ok = false; return; }
    }
    for (int y = 0; y < r.h; y++) memcpy(L.kept + (size_t)y * (size_t)r.w, px + (size_t)(r.y + y) * (size_t)pw + r.x, sizeof(u32) * (size_t)r.w);
    L.kept_at = r; L.kept_ok = true; L.kept_time = ui_time();
}
bool live_canvas(Rect r) {
    if (!L.on || r.w < S(120) || r.h < S(76)) return false;
    Rect room = rect(r.x + S(16), r.y + S(16), r.w - S(32), r.h - S(16));
    if (!L.w) {                                            /* nothing to see yet: loading a network, or a step without pictures */
        draw_rect(r, T.canvas);
        if (L.running) ui_spinner(r.x + r.w / 2.0, r.y + r.h / 2.0 - S(20), 17 * ui_scale, T.accent_hover);
        return true;
    }
    double k = MIN((double)room.w / L.w, (double)room.h / L.h);
    int w = MAX((int)(L.w * k), 1), h = MAX((int)(L.h * k), 1);
    Rect at = rect(room.x + (room.w - w) / 2, room.y + (room.h - h) / 2, w, h);
    L.at = at; L.in = r;
    bool fading = ui_motion && ui_time() < L.until;
    /* while it moves it is made again 25 times a second at most, however often the window is drawn (the mouse, a click) */
    bool fresh = L.kept_moves ? fading && ui_time() - L.kept_time < 0.04 : true;
    if (L.kept_ok && fresh && L.kept_at.x == r.x && L.kept_at.y == r.y && L.kept_at.w == r.w && L.kept_at.h == r.h) {
        int pw;
        u32 *px = ui_pixels(&pw);
        for (int y = 0; y < r.h; y++) memcpy(px + (size_t)(r.y + y) * (size_t)pw + r.x, L.kept + (size_t)y * (size_t)r.w, sizeof(u32) * (size_t)r.w);
    } else {
        draw_rect(r, T.canvas);
        compose();
        stretch(at);
        clip_push(at);
        draw_spots(at);
        clip_pop();
        draw_round_frame(rect_inset(at, -1), 0, 1, 0xff30333a);
        double old = L.before && L.changed ? 1 - ui_smooth(ui_since(L.changed, 0.4)) : 0;
        if (old > 0 && L.before_at.x == r.x && L.before_at.y == r.y && L.before_at.w == r.w && L.before_at.h == r.h) {
            int pw;
            u32 *px = ui_pixels(&pw), a = (u32)(256 * old), b = 256 - a;
            for (int y = 0; y < r.h; y++) {
                u32 *q = px + (size_t)(r.y + y) * (size_t)pw + r.x;
                const u32 *p = L.before + (size_t)y * (size_t)r.w;
                for (int x = 0; x < r.w; x++) q[x] = (((p[x] & 0xff00ff) * a + (q[x] & 0xff00ff) * b) >> 8 & 0xff00ff) | (((p[x] & 0xff00) * a + (q[x] & 0xff00) * b) >> 8 & 0xff00);
            }
        } else if (L.before && L.changed) { free(L.before); L.before = NULL; }
        L.kept_moves = fading;
        keep(r);
    }
    if (fading) ui_moving();
    if (L.running && ui_motion) {
        /* a soft light passes over the picture as long as the step works on it */
        double p = fmod(ui_time() / 3.2, 1);
        int half = S(60), x0 = at.x + (int)(p * (at.w + 2 * half)) - half;
        for (int x = MAX(x0 - half, at.x); x < MIN(x0 + half, at.x + at.w); x++) {
            double f = 1 - fabs((double)(x - x0)) / half;
            draw_rect(rect(x, at.y, 1, at.h), color_alpha(0xffbcd4ff, 0.10 * f * f));
        }
    }
    return true;
}
int live_caption_height(Rect canvas) { return L.on && canvas.w >= S(120) && canvas.h >= S(160) ? S(84) + (canvas.h >= S(400) ? reel_height() : 0) : 0; }
void live_caption(Rect r) {
    draw_rect(r, T.canvas);
    caption(rect(r.x + S(16), r.y + S(8), r.w - S(32), S(60)));
    if (L.running && L.new_thumb && now() - L.thumb_time > 0.2) thumb();
    if (r.h > S(84)) reel_draw(rect(r.x + S(16), r.y + S(74), r.w - S(32), r.h - S(74)));
}
const char *live_image(void) { return L.on ? L.image : ""; }
bool live_place(double *zoom, double *ox, double *oy, int *w, int *h) {
    if (!L.on || !L.w || !L.at.w) return false;
    *zoom = (double)L.at.w / ((double)L.w * L.px);
    *ox = (L.in.x - L.at.x) / *zoom; *oy = (L.in.y - L.at.y) / *zoom;
    *w = L.in.w; *h = L.in.h;
    return true;
}
