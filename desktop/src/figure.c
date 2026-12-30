/* figure.c - see figure.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "app.h"
#include "deflate.h"
#include "figure.h"
#include "view3d.h"

/* ---- PNG ---- */
static u32 crc_of(u32 crc, const u8 *p, size_t n) {
    static u32 table[256];
    if (!table[1]) for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1; table[i] = c; }
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 255] ^ crc >> 8;
    return ~crc;
}
static void be32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static size_t chunk(u8 *out, const char *type, const u8 *data, size_t n) {
    be32(out, (u32)n);
    memcpy(out + 4, type, 4);
    if (n) memcpy(out + 8, data, n);
    be32(out + 8 + n, crc_of(0, out + 4, n + 4));
    return n + 12;
}
void png_save(const char *path, const u32 *px, int w, int h) {
    size_t line = 3 * (size_t)w + 1, packed_n = 0;
    u8 *raw = NEW_RAW(u8, line * (size_t)h);
    for (int y = 0; y < h; y++) {
        u8 *o = raw + (size_t)y * line;
        const u32 *p = px + (size_t)y * (size_t)w, *up = p - w;
        *o++ = y ? 2 : 0;                                      /* the difference to the line above packs better */
        for (int x = 0; x < w; x++, o += 3) {
            u32 c = p[x], u = y ? up[x] : 0;
            o[0] = (u8)((c >> 16) - (u >> 16)); o[1] = (u8)((c >> 8) - (u >> 8)); o[2] = (u8)(c - u);
        }
    }
    u8 *packed = zlib_compress(raw, line * (size_t)h, &packed_n), *file = NEW_RAW(u8, packed_n + 128);
    size_t n = 8;
    memcpy(file, "\x89PNG\r\n\x1a\n", 8);
    u8 head[13] = { [8] = 8, [9] = 2 }, dots[9] = { [8] = 1 };
    be32(head, (u32)w); be32(head + 4, (u32)h);
    be32(dots, 11811); be32(dots + 4, 11811);                  /* per metre: 300 per inch */
    n += chunk(file + n, "IHDR", head, 13);
    n += chunk(file + n, "pHYs", dots, 9);
    n += chunk(file + n, "IDAT", packed, packed_n);
    n += chunk(file + n, "IEND", NULL, 0);
    mem_free(raw); mem_free(packed);
    file_write(path, file, n);
    mem_free(file);
}

/* ---- what is written on it ---- */
static void outlined(int x, int y, const char *s, int style, Color c) {
    int d = MAX(S(1), 1);
    for (int k = 0; k < 8; k++) { static const int dx[8] = { -1, 1, 0, 0, -1, 1, -1, 1 }, dy[8] = { 0, 0, -1, 1, -1, -1, 1, 1 }; draw_text(x + dx[k] * d, y + dy[k] * d, s, style, 0x90000000); }
    draw_text(x, y, s, style, c);
}
static double bar_length(const Viewer *v, double room, char *text, size_t cap) {
    static const double steps[] = { 0.5, 1, 2, 5, 10, 20, 50, 100 };
    double um = v->voxel_xy / 1000;                            /* per pixel of the image */
    int k = 0;
    while (k < COUNT(steps) - 1 && steps[k + 1] / um * v->zoom < room) k++;
    snprintf(text, cap, "%g \xc2\xb5m", steps[k]);
    return steps[k] / um * v->zoom;
}
void figure_scale_bar(const Viewer *v, Rect r, const char *more) {
    if (v->voxel_xy <= 0) return;
    char t[80];
    double len = bar_length(v, r.w * 0.2, t, sizeof t);
    int x = r.x + S(16), y = r.y + r.h - S(18);
    draw_line(x, y + ui_scale, x + len, y + ui_scale, 3.4 * ui_scale, 0x90000000);
    draw_line(x, y, x + len, y, 2 * ui_scale, 0xffe8eaee);
    snprintf(t + strlen(t), sizeof t - strlen(t), "%s", more);
    viewer_text(x, y - S(17), t, 0xffe8eaee);
}
/* the names in the colours of their channels at the top left, the scale bar at the bottom right */
static void annotate(const Viewer *v, Rect r) {
    int style = FONT_BIG | FONT_BOLD, lh = line_height(style) + S(2), y = r.y + S(12);
    const char *said[32];
    int n = 0;
    for (int pass = 0; pass < 2; pass++) for (int i = v->layers.n - 1; i >= 0; i--) {      /* images first; then channels of which only spots are shown */
        const Layer *l = v->layers.v[i];
        if (!l->visible || l->opacity <= 0 || (pass ? l->kind != LAYER_POINTS || !*l->channel || !l->points.n : l->kind != LAYER_IMAGE)) continue;
        const char *name = *l->channel ? l->channel : l->name;
        bool there = false;
        for (int q = 0; q < n && !there; q++) there = str_eq(said[q], name);
        if (there || n == COUNT(said)) continue;
        said[n++] = name;
        Color c = l->kind == LAYER_IMAGE ? viewer_colormap_color(l->cmap) : l->points.v[0].color;
        double light = 0.3 * (c >> 16 & 255) + 0.59 * (c >> 8 & 255) + 0.11 * (c & 255);      /* pure blue is hard to read */
        outlined(r.x + S(14), y, name, style, color_mix(c | 0xff000000u, 0xffffffff, light > 90 ? 0.2 : 0.42));
        y += lh;
    }
    if (v->voxel_xy <= 0) return;
    char t[80];
    double len = bar_length(v, r.w * 0.25, t, sizeof t);
    double x1 = r.x + r.w - S(16), by = r.y + r.h - S(18), th = 4 * ui_scale;
    draw_rect(rect((int)(x1 - len) - S(1), (int)by - S(1), (int)len + 2 * S(1), (int)th + 2 * S(1)), 0x90000000);
    draw_rect(rect((int)(x1 - len), (int)by, (int)(len + 0.5), (int)th), 0xffffffff);
    outlined((int)(x1 - len / 2 - text_width(t, style) / 2.0), (int)by - lh - S(3), t, style, 0xffffffff);
}

/* ---- the button ---- */
static char *asked;                                        /* the file that is to be written */
static void picked(const char *path, void *ctx) { (void)ctx; mem_free(asked); asked = str_dup(path); ui_refresh(); }
static void ask(void) {
    const char *stem = review_open_name(), *folder = json_text(viewer_setting("figure_folder"), A.outputdir);
    if (!dir_exists(folder)) folder = A.outputdir;
    char *path = NULL;
    for (int i = 1; i < 1000; i++) {                           /* the next number that is free */
        char *name = str_fmt(i == 1 ? "%s_figure.png" : "%s_figure_%d.png", *stem ? stem : "buddy", i);
        mem_free(path);
        path = path_join(folder, name);
        mem_free(name);
        if (!file_exists(path)) break;
    }
    dialog_pick(PICK_SAVE, "Save this view as a picture", path, ".png", picked, NULL);
    mem_free(path);
}
void figure_button(Viewer *v, Rect r) {
    if (ui_button(r, "Figure", v->w > 0 ? 0 : UI_DISABLED)) ask();
    ui_tooltip(r, "Save this view as a clean picture (PNG) for a slide or a paper, with a scale bar and the names of the channels. It shows what you see now, without the boxes around cells to check.");
}
static void write_out(const u32 *px, int w, int h) {
    Guard g;
    if (TRY(&g)) {
        png_save(asked, px, w, h);
        char *folder = path_dir(asked);
        viewer_setting_set("figure_folder", json_str(folder));
        mem_free(folder);
        app_toast(false, "Figure saved: %s  (%d x %d)", path_name(asked), w, h);
        guard_ok(&g);
    } else app_toast(true, "The figure could not be saved: %s", g.message);
    mem_free(asked);
    asked = NULL;
}
void figure_before_frame(Viewer *v) {
    static double told;
    if (!asked) return;
    bool deep = view3d_open();                                 /* the 3D view, or the flat one */
    if (deep && !told) { told = now(); app_toast(false, "Drawing the figure\xe2\x80\xa6"); }      /* takes a moment without a graphics card: said first */
    if (deep && now() - told < 0.3) { ui_refresh(); return; }
    told = 0;
    double tic = now();
    Rect part = deep ? v->canvas : viewer_image_part(v);
    if (part.w < 8 || part.h < 8) { app_toast(true, "The image is not in view"); mem_free(asked); asked = NULL; return; }
    int k = CLAMP((int)ceil(1800.0 / MAX(part.w, part.h)), 2, 4);
    int w = part.w * k, h = part.h * k;
    u32 *px = NEW(u32, (size_t)w * (size_t)h);
    if (deep) view3d_draw_large(v, px, k); else viewer_draw_large(v, px, part, k);
    double scale = ui_scale, zoom = v->zoom;
    ui_scale *= k; v->zoom *= k;                               /* the names and the bar are as large as everything else */
    annotate(v, rect(0, 0, w, h));
    ui_scale = scale; v->zoom = zoom;
    write_out(px, w, h);
    mem_free(px);
    log_line("Figure drawn in %.2f s", now() - tic);
}
