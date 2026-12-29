/* ui_draw.c - rectangles, lines, circles and text in the pixel buffer. */
#include <math.h>
#include "ui.h"
#include "font.h"

Theme T = {
    .window = 0xff16171b, .panel = 0xff1e2025, .panel_alt = 0xff262930, .field = 0xff141519, .field_hover = 0xff1a1c21,
    .border = 0xff33363f, .border_strong = 0xff4d525d, .text = 0xffe8eaee, .text_dim = 0xffa6abb6, .text_off = 0xff6a6f7a,
    .accent = 0xff4a86f0, .accent_hover = 0xff5c95f5, .accent_text = 0xffffffff, .button = 0xff2d3038, .button_hover = 0xff393d47,
    .button_down = 0xff25282e, .select = 0xff2b4466, .error = 0xffec6a64, .warn = 0xffe3b455, .ok = 0xff6fc47d,
    .canvas = 0xff0a0b0d, .shadow = 0x60000000,
};

static struct { u32 *px; int w, h; Rect clip[32]; int clips; } D;

Rect rect_inset(Rect r, int d) { return rect(r.x + d, r.y + d, MAX(r.w - 2 * d, 0), MAX(r.h - 2 * d, 0)); }
Rect rect_and(Rect a, Rect b) {
    int x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y), x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);
    return rect(x0, y0, MAX(x1 - x0, 0), MAX(y1 - y0, 0));
}
Rect cut_top(Rect *r, int h) { h = MIN(h, r->h); Rect o = rect(r->x, r->y, r->w, h); r->y += h; r->h -= h; return o; }
Rect cut_bottom(Rect *r, int h) { h = MIN(h, r->h); Rect o = rect(r->x, r->y + r->h - h, r->w, h); r->h -= h; return o; }
Rect cut_left(Rect *r, int w) { w = MIN(w, r->w); Rect o = rect(r->x, r->y, w, r->h); r->x += w; r->w -= w; return o; }
Rect cut_right(Rect *r, int w) { w = MIN(w, r->w); Rect o = rect(r->x + r->w - w, r->y, w, r->h); r->w -= w; return o; }

Color color_mix(Color a, Color b, double t) {
    u32 o = 0;
    for (int s = 0; s < 32; s += 8) {
        double x = (a >> s & 255) * (1 - t) + (b >> s & 255) * t;
        o |= (u32)(x + 0.5) << s;
    }
    return o;
}
Color color_alpha(Color c, double alpha) { return (c & 0xffffff) | (u32)((c >> 24) * CLAMP(alpha, 0, 1) + 0.5) << 24; }

void draw_target(u32 *pixels, int w, int h) { D.px = pixels; D.w = w; D.h = h; D.clips = 1; D.clip[0] = rect(0, 0, w, h); }
u32 *ui_pixels(int *w) { *w = D.w; return D.px; }
void clip_push(Rect r) {
    Rect c = rect_and(r, D.clip[D.clips - 1]);
    if (D.clips < COUNT(D.clip)) D.clip[D.clips++] = c;
}
void clip_pop(void) { if (D.clips > 1) D.clips--; }
Rect clip_now(void) { return D.clip[D.clips - 1]; }

static inline void blend(u32 *p, Color c, u32 a) {                      /* a: 0..255 */
    if (a >= 255) { *p = c & 0xffffff; return; }
    u32 d = *p, na = 255 - a;
    u32 rb = ((c & 0xff00ff) * a + (d & 0xff00ff) * na + 0x800080) >> 8 & 0xff00ff;
    u32 g = ((c & 0x00ff00) * a + (d & 0x00ff00) * na + 0x008000) >> 8 & 0x00ff00;
    *p = rb | g;
}

void draw_rect(Rect r, Color c) {
    r = rect_and(r, clip_now());
    u32 a = c >> 24;
    if (!a || r.w <= 0 || r.h <= 0) return;
    for (int y = r.y; y < r.y + r.h; y++) {
        u32 *p = D.px + (size_t)y * (size_t)D.w + r.x;
        if (a == 255) for (int x = 0; x < r.w; x++) p[x] = c & 0xffffff;
        else for (int x = 0; x < r.w; x++) blend(p + x, c, a);
    }
}
void draw_frame(Rect r, int t, Color c) {
    draw_rect(rect(r.x, r.y, r.w, t), c);
    draw_rect(rect(r.x, r.y + r.h - t, r.w, t), c);
    draw_rect(rect(r.x, r.y + t, t, r.h - 2 * t), c);
    draw_rect(rect(r.x + r.w - t, r.y + t, t, r.h - 2 * t), c);
}

/* one corner of a rounded rectangle; inner > 0: only the ring between the radii */
static void corner(int cx, int cy, int x0, int y0, int rad, double inner, Color c) {
    Rect cl = clip_now();
    u32 a = c >> 24;
    for (int y = y0; y < y0 + rad; y++) {
        if (y < cl.y || y >= cl.y + cl.h) continue;
        for (int x = x0; x < x0 + rad; x++) {
            if (x < cl.x || x >= cl.x + cl.w) continue;
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy, d = sqrt(dx * dx + dy * dy);
            double cov = CLAMP(rad - d + 0.5, 0, 1);
            if (inner >= 0) cov -= CLAMP(inner - d + 0.5, 0, 1);
            if (cov > 0.004) blend(D.px + (size_t)y * (size_t)D.w + x, c, (u32)(a * cov + 0.5));
        }
    }
}
void draw_round(Rect r, int rad, Color c) {
    rad = MIN(rad, MIN(r.w, r.h) / 2);
    if (rad <= 0) { draw_rect(r, c); return; }
    draw_rect(rect(r.x + rad, r.y, r.w - 2 * rad, rad), c);
    draw_rect(rect(r.x, r.y + rad, r.w, r.h - 2 * rad), c);
    draw_rect(rect(r.x + rad, r.y + r.h - rad, r.w - 2 * rad, rad), c);
    corner(r.x + rad, r.y + rad, r.x, r.y, rad, -1, c);
    corner(r.x + r.w - rad, r.y + rad, r.x + r.w - rad, r.y, rad, -1, c);
    corner(r.x + rad, r.y + r.h - rad, r.x, r.y + r.h - rad, rad, -1, c);
    corner(r.x + r.w - rad, r.y + r.h - rad, r.x + r.w - rad, r.y + r.h - rad, rad, -1, c);
}
void draw_round_frame(Rect r, int rad, int t, Color c) {
    rad = MIN(rad, MIN(r.w, r.h) / 2);
    if (rad <= t) { draw_frame(r, t, c); return; }
    draw_rect(rect(r.x + rad, r.y, r.w - 2 * rad, t), c);
    draw_rect(rect(r.x + rad, r.y + r.h - t, r.w - 2 * rad, t), c);
    draw_rect(rect(r.x, r.y + rad, t, r.h - 2 * rad), c);
    draw_rect(rect(r.x + r.w - t, r.y + rad, t, r.h - 2 * rad), c);
    corner(r.x + rad, r.y + rad, r.x, r.y, rad, rad - t, c);
    corner(r.x + r.w - rad, r.y + rad, r.x + r.w - rad, r.y, rad, rad - t, c);
    corner(r.x + rad, r.y + r.h - rad, r.x, r.y + r.h - rad, rad, rad - t, c);
    corner(r.x + r.w - rad, r.y + r.h - rad, r.x + r.w - rad, r.y + r.h - rad, rad, rad - t, c);
}
void draw_shadow(Rect r, int size) {
    for (int i = size; i >= 1; i--) {
        Rect s = rect(r.x - i, r.y - i + size / 3, r.w + 2 * i, r.h + 2 * i);
        draw_round_frame(s, i + S(6), 1, color_alpha(T.shadow, 0.5 * (1 - (double)i / (size + 1))));
    }
}

void draw_line(double x0, double y0, double x1, double y1, double width, Color c) {
    Rect cl = clip_now();
    u32 a = c >> 24;
    double dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, hw = width / 2;
    if (!a || cl.w <= 0 || cl.h <= 0) return;
    double e = hw + 1;
    bool steep = fabs(dy) >= fabs(dx);
    /* walk along the longer direction, and look only at the pixels near the line */
    double a0 = steep ? y0 : x0, a1 = steep ? y1 : x1, b0 = steep ? x0 : y0, b1 = steep ? x1 : y1;
    if (a0 > a1) { double t = a0; a0 = a1; a1 = t; t = b0; b0 = b1; b1 = t; }
    double slope = a1 > a0 ? (b1 - b0) / (a1 - a0) : 0;
    double reach = e * sqrt(1 + slope * slope) + 1;
    int lo = (int)floor(a0 - e), hi = (int)ceil(a1 + e);
    int amin = steep ? cl.y : cl.x, amax = steep ? cl.y + cl.h : cl.x + cl.w;
    int bmin = steep ? cl.x : cl.y, bmax = steep ? cl.x + cl.w : cl.y + cl.h;
    lo = MAX(lo, amin); hi = MIN(hi, amax - 1);
    for (int i = lo; i <= hi; i++) {
        double t = CLAMP(i + 0.5, a0, a1);
        double bc = b0 + (t - a0) * slope;
        int j0 = MAX((int)floor(bc - reach), bmin), j1 = MIN((int)ceil(bc + reach), bmax - 1);
        for (int j = j0; j <= j1; j++) {
            double px = (steep ? j : i) + 0.5, py = (steep ? i : j) + 0.5;
            double u = len2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0;
            u = CLAMP(u, 0, 1);
            double qx = x0 + u * dx - px, qy = y0 + u * dy - py;
            double cov = hw - sqrt(qx * qx + qy * qy) + 0.5;
            if (cov <= 0.004) continue;
            blend(D.px + (size_t)(steep ? i : j) * (size_t)D.w + (steep ? j : i), c, (u32)(a * MIN(cov, 1) + 0.5));
        }
    }
}
void draw_box(double x0, double y0, double x1, double y1, double width, Color c) {
    double h = width / 2;
    draw_line(x0 - h, y0, x1 + h, y0, width, c);
    draw_line(x0 - h, y1, x1 + h, y1, width, c);
    draw_line(x0, y0 + h, x0, y1 - h, width, c);
    draw_line(x1, y0 + h, x1, y1 - h, width, c);
}
void draw_ring(double cx, double cy, double radius, double width, Color c) {
    Rect cl = clip_now();
    u32 a = c >> 24;
    double out = radius + width / 2, in = radius - width / 2;
    int x0 = MAX((int)floor(cx - out - 1), cl.x), x1 = MIN((int)ceil(cx + out + 1), cl.x + cl.w - 1);
    int y0 = MAX((int)floor(cy - out - 1), cl.y), y1 = MIN((int)ceil(cy + out + 1), cl.y + cl.h - 1);
    if (!a) return;
    for (int y = y0; y <= y1; y++) {
        double dy = y + 0.5 - cy;
        for (int x = x0; x <= x1; x++) {
            double dx = x + 0.5 - cx, d = sqrt(dx * dx + dy * dy);
            double cov = CLAMP(out - d + 0.5, 0, 1);
            if (in > 0) cov -= CLAMP(in - d + 0.5, 0, 1);
            if (cov > 0.004) blend(D.px + (size_t)y * (size_t)D.w + x, c, (u32)(a * cov + 0.5));
        }
    }
}
void draw_disc(double cx, double cy, double radius, Color c) { draw_ring(cx, cy, radius / 2, radius, c); }
void draw_ellipse(double cx, double cy, double rx, double ry, double width, Color edge, Color face) {
    if (fabs(rx - ry) < 0.5) {
        if (face >> 24) draw_disc(cx, cy, rx, face);
        if (edge >> 24 && width > 0) draw_ring(cx, cy, rx, width, edge);
        return;
    }
    Rect cl = clip_now();
    if (face >> 24) {
        int y0 = MAX((int)floor(cy - ry), cl.y), y1 = MIN((int)ceil(cy + ry), cl.y + cl.h - 1);
        for (int y = y0; y <= y1; y++) {
            double t = (y + 0.5 - cy) / ry;
            if (fabs(t) >= 1) continue;
            double half = rx * sqrt(1 - t * t);
            draw_rect(rect((int)(cx - half + 0.5), y, (int)(2 * half + 0.5), 1), face);
        }
    }
    if (edge >> 24 && width > 0) {
        int n = CLAMP((int)(rx + ry) / 2, 16, 96);
        double px = cx + rx, py = cy;
        for (int i = 1; i <= n; i++) {
            double t = 6.283185307179586 * i / n, x = cx + rx * cos(t), y = cy + ry * sin(t);
            draw_line(px, py, x, y, width, edge);
            px = x; py = y;
        }
    }
}

/* ---- text ---- */
double font_px(int style) {
    static double cache[3], cache_scale;
    int k = style & 3;
    if (cache_scale != ui_scale) { cache_scale = ui_scale; cache[0] = cache[1] = cache[2] = 0; }
    if (!cache[k]) cache[k] = font_size_snap((k == FONT_SMALL ? 11.6 : k == FONT_BIG ? 15.5 : 13.2) * ui_scale);
    return cache[k];
}
int line_height(int style) { double s = font_px(style); return font_ascent_px(s) + font_descent_px(s); }
int text_width_n(const char *s, int bytes, int style) {
    return (int)ceil(font_text_width(s, bytes, font_px(style)) + (style & FONT_BOLD ? ui_scale * 0.6 : 0));
}
int text_width(const char *s, int style) { return text_width_n(s, -1, style); }

static void glyph_blit(const FontGlyph *g, int x, int y, Color c) {
    Rect cl = clip_now();
    u32 a = c >> 24;
    int x0 = MAX(x, cl.x), x1 = MIN(x + g->w, cl.x + cl.w), y0 = MAX(y, cl.y), y1 = MIN(y + g->h, cl.y + cl.h);
    for (int py = y0; py < y1; py++) {
        const u8 *cov = g->cov + (size_t)(py - y) * (size_t)g->w - x;
        u32 *p = D.px + (size_t)py * (size_t)D.w;
        for (int px = x0; px < x1; px++) if (cov[px]) blend(p + px, c, (cov[px] * a + 127) / 255);
    }
}
void draw_text_n(int x, int y, const char *s, int bytes, int style, Color c) {
    double size = font_px(style), pen = x;
    int base = y + font_ascent_px(size);
    const char *end = bytes < 0 ? s + strlen(s) : s + bytes;
    Rect cl = clip_now();
    if (y >= cl.y + cl.h || y + line_height(style) <= cl.y) return;
    while (s < end && *s) {
        u32 code = utf8_next(&s);
        if (code == '\n' || code == '\r') code = ' ';
        double adv = font_advance(code, size);
        if (pen + adv >= cl.x - size && pen <= cl.x + cl.w) {
            int ix = (int)floor(pen), phase = (int)((pen - ix) * 4);
            const FontGlyph *g = font_glyph(code, size, phase);
            if (g->cov) {
                glyph_blit(g, ix + g->left, base - g->top, c);
                if (style & FONT_BOLD) {
                    double p2 = pen + ui_scale * 0.6;
                    int ix2 = (int)floor(p2);
                    const FontGlyph *g2 = font_glyph(code, size, (int)((p2 - ix2) * 4));
                    glyph_blit(g2, ix2 + g2->left, base - g2->top, c);
                }
            }
        }
        pen += adv;
    }
}
void draw_text(int x, int y, const char *s, int style, Color c) { draw_text_n(x, y, s, -1, style, c); }

void draw_text_in(Rect r, const char *s, int style, Color c, int align) {
    if (!s || r.w <= 0) return;
    int w = text_width(s, style), y = r.y + (r.h - line_height(style)) / 2;
    if (w <= r.w) {
        int x = align == ALIGN_CENTER ? r.x + (r.w - w) / 2 : align == ALIGN_RIGHT ? r.x + r.w - w : r.x;
        draw_text(x, y, s, style, c);
        return;
    }
    /* too long: as many characters as fit, then "..." */
    double size = font_px(style), dots = font_advance(0x2026, size), used = 0;
    const char *p = s;
    while (*p) {
        const char *q = p;
        double adv = font_advance(utf8_next(&q), size);
        if (used + adv + dots > r.w) break;
        used += adv; p = q;
    }
    clip_push(r);
    draw_text_n(r.x, y, s, (int)(p - s), style, c);
    draw_text(r.x + (int)ceil(used), y, "\xe2\x80\xa6", style, c);
    clip_pop();
}

int draw_text_wrap(Rect r, const char *s, int style, Color c, bool draw) {
    double size = font_px(style);
    int lh = line_height(style) + S(2), y = r.y;
    if (!s) return 0;
    while (*s) {
        /* one line: up to the last space that fits; a word longer than the line is cut */
        const char *p = s, *brk = NULL;
        double w = 0;
        while (*p && *p != '\n') {
            const char *q = p;
            u32 code = utf8_next(&q);
            double adv = font_advance(code, size);
            if (w + adv > r.w && p > s) break;
            if (code == ' ') brk = p;
            w += adv; p = q;
        }
        const char *end = p;
        if (*p && *p != '\n' && brk && brk > s) end = brk;
        if (draw) draw_text_n(r.x, y, s, (int)(end - s), style, c);
        y += lh;
        s = end;
        if (*s == '\n') s++;
        else while (*s == ' ') s++;
    }
    return y - r.y;
}
