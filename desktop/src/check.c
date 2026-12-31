/* check.c - a threshold is set on one image, but it is used for all of them. This row of small pictures below the image shows
   what it does to three others from the same folder: the channel after the background filter, with a ring around every spot
   above the threshold and their number, which follow the slider. Each image is read, filtered and searched in the background,
   exactly as Filter and Detect do it; only the projection and the list of spots are kept.
   Idem for Glint, which has no threshold: it sets its cut for every image by itself. It is slow, so it
   looks at the busiest part of large images, always of the same size: the same image gives the same answer every time. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "check.h"

enum { TILES = 3 };
typedef struct {
    char file[2048], problem[300];
    Arr pic;                                    /* maximum projection of the filtered channel, U16 */
    double lo, hi, own;                         /* the contrast; own: what is bright in this image, whatever else is open */
    Peak *peak; int peaks;
    u32 *above;
    double cut; bool no_valley, part;           /* Glint; part: only the busiest part of the image */
    double zoom, y, x;                          /* the point of the image in the middle of the picture; zoom relative to the first view */
    double born, read, found;                   /* read, found: seconds it took to read and filter it, and to find its spots */
    bool done;
} Tile;
static struct {
    CheckSettings s;
    Tile t[TILES];
    int n, turn;                                /* turn: "Others" was pressed so often */
    long as, run;                               /* the image in the viewer it belongs to; counts the starts: results of an earlier one are thrown away */
    bool on, looking;
    int held; double grab_y, grab_x;
} K = { .held = -1 };

static void tile_free(Tile *t) { arr_free(&t->pic); mem_free(t->peak); mem_free(t->above); memset(t, 0, sizeof *t); }
void check_end(void) {
    for (int i = 0; i < TILES; i++) tile_free(&K.t[i]);
    K.n = 0; K.on = K.looking = false; K.held = -1;
    K.run++;
}
bool check_shows(const char *channel, bool glint) { return K.on && K.s.glint == glint && K.as == A.viewer->emptied && str_eq(K.s.channel, channel); }
void check_threshold(const char *channel, double threshold) { if (K.on && !K.s.glint && str_eq(K.s.channel, channel)) K.s.threshold = threshold; }

/* ---- one image after the other, in the background ---- */
typedef struct { CheckSettings s; long run; int turn, tile; char file[TILES][2048]; int files; Tile out; } CheckJob;
static void next_image(CheckJob *j);
static void look_work(void *ctx) {                          /* which images: spread over the list, so that different strains or slides come along */
    CheckJob *j = ctx;
    char *dir = path_dir(j->s.image);
    EngineImages all = engine_list_images(j->s.cfg, dir, "");
    struct { const char **v; int n, cap; } other = {0};
    for (int i = 0; i < all.n; i++) if (all.v[i].source && !str_eq(all.v[i].source, path_name(j->s.image))) PUSH(other, all.v[i].source);
    j->files = MIN(other.n, TILES);
    for (int k = 0; k < j->files; k++) {
        int at = (int)(((k + 0.5) * other.n / j->files)) + j->turn;
        char *p = path_join(dir, other.v[at % other.n]);
        snprintf(j->file[k], sizeof j->file[k], "%s", p);
    }
}
static void look_done(void *ctx, const char *error) {
    CheckJob *j = ctx;
    if (j->run != K.run) { free(j); return; }
    K.looking = false;
    if (error || !j->files) {
        app_toast(true, "%s", error ? error : "There are no other images in the folder of this one");
        check_end();
        free(j);
        return;
    }
    K.n = j->files;
    for (int i = 0; i < K.n; i++) snprintf(K.t[i].file, sizeof K.t[i].file, "%s", j->file[i]);
    j->tile = 0;
    next_image(j);
}
/* where the signal is: counted in blocks, by the bright pixels of the filtered projection */
static Area busiest(Arr pic, int part, double bright) {
    enum { B = 32 };
    Area all = { 0, 0, pic.h, pic.w };
    if (!part || (pic.h <= part && pic.w <= part)) return all;
    int bh = (pic.h + B - 1) / B, bw = (pic.w + B - 1) / B, ph = MIN(part, pic.h), pw = MIN(part, pic.w);
    i64 *sum = NEW(i64, (size_t)(bh + 1) * (size_t)(bw + 1)), best = -1;
    const u16 *p = pic.p;
    for (int y = 0; y < pic.h; y++) for (int x = 0; x < pic.w; x++) if (p[(size_t)y * (size_t)pic.w + (size_t)x] > bright) sum[(y / B + 1) * (bw + 1) + x / B + 1]++;
    for (int y = 1; y <= bh; y++) for (int x = 1; x <= bw; x++) sum[y * (bw + 1) + x] += sum[(y - 1) * (bw + 1) + x] + sum[y * (bw + 1) + x - 1] - sum[(y - 1) * (bw + 1) + x - 1];
    Area a = all;
    for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
        int y1 = MIN(y + ph / B, bh), x1 = MIN(x + pw / B, bw);
        i64 n = sum[y1 * (bw + 1) + x1] - sum[y * (bw + 1) + x1] - sum[y1 * (bw + 1) + x] + sum[y * (bw + 1) + x];
        if (n > best) { best = n; a.y0 = MIN(y * B, pic.h - ph); a.x0 = MIN(x * B, pic.w - pw); }
    }
    a.y1 = a.y0 + ph; a.x1 = a.x0 + pw;
    mem_free(sum);
    return a;
}
static void contrast_of(CheckJob *j) {
    Tile *t = &j->out;
    double shown[2], full[2];
    t->lo = 0; t->hi = 1000;
    if (app_auto_contrast(t->pic, "filtered", NULL, shown, full)) { t->lo = shown[0]; t->hi = MAX(shown[1], shown[0] + 1); }
    t->own = (t->lo + t->hi) / 2;
    t->hi = MAX(t->hi, 0.3 * j->s.bright);                    /* an image without spots stays dark, its noise is not blown up */
}
static void glint_work(CheckJob *j) {
    Tile *t = &j->out;
    double from = now();
    EngineRead r = engine_read_image(j->s.cfg, j->file[j->tile], NULL);
    Arr in[8];
    int n = 0, target = -1;
    arr_free(&r.dic);
    for (int i = 0; i < r.n; i++) {
        if (str_eq(r.channel[i].name, "DAPI")) { arr_free(&r.channel[i].stack); continue; }
        if (n == COUNT(in)) fail("Glint: at most 8 spot channels");
        if (str_eq(r.channel[i].name, j->s.channel)) target = n;
        in[n++] = r.channel[i].stack;
    }
    if (target < 0) fail("%s has no channel %s", path_name(j->file[j->tile]), j->s.channel);
    Arr filtered = engine_filter(in[target], j->s.sigma);
    t->pic = max_project_all_cores(filtered);
    arr_free(&filtered);
    check_cancel();
    contrast_of(j);
    Area a = busiest(t->pic, j->s.part, t->own);
    t->read = now() - from;
    from = now();
    GlintAnswer g = tuning_glint(in, n, target, a);
    t->found = now() - from;
    for (int i = 0; i < n; i++) arr_free(&in[i]);
    if (a.y1 - a.y0 < t->pic.h || a.x1 - a.x0 < t->pic.w) {  /* only that part is shown */
        Arr part = arr_new(t->pic.type, 1, a.y1 - a.y0, a.x1 - a.x0);
        for (int y = 0; y < part.h; y++) memcpy((u16 *)part.p + (size_t)y * (size_t)part.w, (const u16 *)t->pic.p + (size_t)(y + a.y0) * (size_t)t->pic.w + a.x0, (size_t)part.w * sizeof(u16));
        arr_free(&t->pic);
        t->pic = part;
        t->part = true;
        for (int i = 0; i < g.spots; i++) { g.spot[i].y -= (float)a.y0; g.spot[i].x -= (float)a.x0; }
    }
    t->peak = g.spot; t->peaks = g.spots; t->cut = g.cut; t->no_valley = g.no_valley;
}
static void read_work(void *ctx) {
    CheckJob *j = ctx;
    if (j->s.glint) { glint_work(j); return; }
    Tile *t = &j->out;
    Arr raw = engine_read_channel(j->s.cfg, j->file[j->tile], j->s.channel);
    Arr filtered = engine_filter(raw, j->s.sigma);
    arr_free(&raw);
    check_cancel();
    Arr pic = max_project_all_cores(filtered);
    EngineDetect d = engine_detect(filtered, j->s.scale, j->s.radius, NULL);
    arr_free(&filtered);
    t->above = tuning_counts_above(d.log, d.maxima, &t->peak, &t->peaks);
    arr_free(&d.log); arr_free(&d.maxima);
    if (!t->above) fail("the image is not in the expected form");
    t->pic = pic;
    contrast_of(j);
}
/* the first view: the part with the most to see. Counted in blocks, by the brightest candidates, so that it does not depend on the threshold */
static void first_view(Tile *t) {
    enum { B = 64 };
    int bh = t->pic.h / B + 1, bw = t->pic.w / B + 1, best = -1, n = K.s.glint ? t->peaks : stage_count(t->peak, t->peaks, 20);
    if (n < 30) n = MIN(t->peaks, 30);
    t->zoom = 1;
    if (!n) { t->y = t->pic.h / 2.0; t->x = t->pic.w / 2.0; return; }
    int *c = NEW(int, (size_t)bh * (size_t)bw);
    for (int i = 0; i < n; i++) c[(int)t->peak[i].y / B * bw + (int)t->peak[i].x / B]++;
    for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
        int sum = 0;
        for (int b = MAX(y - 1, 0); b <= MIN(y + 1, bh - 1); b++) for (int a = MAX(x - 1, 0); a <= MIN(x + 1, bw - 1); a++) sum += c[b * bw + a];
        if (sum > best) { best = sum; t->y = (y + 0.5) * B; t->x = (x + 0.5) * B; }
    }
    mem_free(c);
}
static void read_done(void *ctx, const char *error) {
    CheckJob *j = ctx;
    if (j->run != K.run) { if (!error) tile_free(&j->out); free(j); return; }
    Tile *t = &K.t[j->tile];
    if (error) snprintf(t->problem, sizeof t->problem, "%s", error);
    else {
        memcpy(j->out.file, t->file, sizeof t->file);
        *t = j->out;
        first_view(t);
    }
    t->done = true; t->born = now();
    j->tile++;
    memset(&j->out, 0, sizeof j->out);
    if (j->tile < K.n) next_image(j); else free(j);
}
static void next_image(CheckJob *j) {
    const char *it = j->s.glint ? "Glint" : "the threshold";
    char *what = K.n > 1 ? str_fmt("Trying %s on other images\xe2\x80\xa6 %d of %d", it, j->tile + 1, K.n) : str_fmt("Trying %s on another image\xe2\x80\xa6", it);
    app_job(what, read_work, read_done, j);
    mem_free(what);
}
void check_start(const CheckSettings *s) {
    int turn = K.on && str_eq(K.s.image, s->image) ? K.turn + 1 : 0;
    CheckSettings copy = *s;                                /* s may be K.s */
    check_end();
    K.s = copy; K.turn = turn; K.on = K.looking = true; K.as = A.viewer->emptied;
    CheckJob *j = calloc(1, sizeof *j);
    j->s = copy; j->turn = turn; j->run = K.run;
    app_job("Looking for other images\xe2\x80\xa6", look_work, look_done, j);
}

bool check_ready(void) {
    if (K.looking || A.jobs) return false;
    for (int i = 0; i < K.n; i++) if (!K.t[i].done) return false;
    return true;
}
bool check_report(Buf *b) {
    bool good = K.n > 0;
    if (!good) buf_fmt(b, "no other images were tried\n");
    for (int i = 0; i < K.n; i++) {
        const Tile *t = &K.t[i];
        if (*t->problem) { buf_fmt(b, "%s: ERROR %s\n", path_name(t->file), t->problem); good = false; }
        else buf_fmt(b, "%s, %d x %d pixels%s: %d spots, cut %.3f%s; reading and filter %.1f s, Glint %.1f s\n", path_name(t->file), t->pic.h, t->pic.w,
                     t->part ? " (the busiest part)" : "", t->peaks, t->cut, t->no_valley ? " (no clear gap)" : "", t->read, t->found);
    }
    return good;
}

/* ---- drawing ---- */
int check_height(Rect canvas) {
    if (K.on && K.as != A.viewer->emptied) check_end();         /* another image was opened */
    return K.on && canvas.h > S(420) ? CLAMP(canvas.h / 3, S(190), S(300)) : 0;
}
static void draw_picture(const Tile *t, Rect r, double k, double alpha) {
    int pw;
    u32 *px = ui_pixels(&pw);
    Rect c = rect_and(r, clip_now());
    const u16 *p = t->pic.p;
    int w = t->pic.w, h = t->pic.h, cr = (int)(K.s.color >> 16 & 255), cg = (int)(K.s.color >> 8 & 255), cb = (int)(K.s.color & 255);
    double scale = alpha * 256 / (t->hi - t->lo);
    for (int y = c.y; y < c.y + c.h; y++) {
        double fy = t->y + (y + 0.5 - r.y - r.h / 2.0) / k - 0.5;
        int y0 = (int)floor(fy);
        double ty = fy - y0;
        u32 *o = px + (size_t)y * (size_t)pw;
        for (int x = c.x; x < c.x + c.w; x++) {
            double fx = t->x + (x + 0.5 - r.x - r.w / 2.0) / k - 0.5;
            int x0 = (int)floor(fx);
            if (y0 < 0 || x0 < 0 || y0 + 1 >= h || x0 + 1 >= w) { o[x] = T.canvas & 0xffffff; continue; }
            double tx = fx - x0;
            const u16 *a = p + (size_t)y0 * (size_t)w + x0, *b = a + w;
            double v = (a[0] * (1 - tx) + a[1] * tx) * (1 - ty) + (b[0] * (1 - tx) + b[1] * tx) * ty;
            int q = (int)CLAMP((v - t->lo) * scale, 0, 256 * alpha);
            o[x] = (u32)MIN(cr * q >> 8, 255) << 16 | (u32)MIN(cg * q >> 8, 255) << 8 | (u32)MIN(cb * q >> 8, 255);
        }
    }
}
/* names of one folder often begin with the same long words: when there is no room the picture shows from the word that differs */
static void draw_name(Rect head, const char *name) {
    const char *from = name, *open = path_name(K.s.image);
    if (text_width(name, FONT_SMALL) > head.w) for (int i = 0; name[i] && name[i] == open[i]; i++) if (name[i] == '_' || name[i] == ' ' || name[i] == '-') from = name + i + 1;
    char t[310];
    snprintf(t, sizeof t, "%s%s", from > name ? "\xe2\x80\xa6" : "", from);
    draw_text_in(head, t, FONT_SMALL, T.text_dim, ALIGN_LEFT);
    if (text_width(name, FONT_SMALL) > head.w) ui_tooltip(head, name);
}
static void draw_tile(int i, Rect r) {
    Tile *t = &K.t[i];
    draw_round(r, S(6), T.panel);
    Rect pic = rect_inset(r, S(2)), head = cut_top(&pic, S(26));
    ui_push_id("check tile", i);
    char name[300];
    snprintf(name, sizeof name, "%s", path_name(t->file));
    char *dot = strrchr(name, '.');
    if (dot) *dot = 0;
    head = rect(head.x + S(8), head.y, head.w - S(16), head.h);
    if (!t->done) {
        ui_spinner(pic.x + pic.w / 2.0, pic.y + pic.h / 2.0, 9 * ui_scale, T.accent_hover);
        draw_name(head, name);
    } else if (*t->problem) {
        draw_name(head, name);
        draw_text_wrap(rect_inset(pic, S(10)), t->problem, FONT_SMALL, T.error, true);
    } else {
        int level = (int)CLAMP(K.s.threshold, 4, 65535), spots = K.s.glint ? t->peaks : (int)t->above[level];
        char num[40];
        snprintf(num, sizeof num, "%d spots", ui_count("spots", spots));
        int w = text_width(num, FONT_NORMAL | FONT_BOLD) + S(4);
        draw_text_in(cut_right(&head, w), num, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_RIGHT);
        cut_right(&head, S(8));
        draw_name(head, name);
        double base = MIN(pic.w, pic.h) / 190.0, k = base * t->zoom;               /* about as large as a cell or two at first */
        Touch hand = ui_touch(ui_id("pic"), pic);
        if (hand.pressed) { K.held = i; K.grab_y = t->y + (ui_mouse_y() - pic.y) / k; K.grab_x = t->x + (ui_mouse_x() - pic.x) / k; }
        if (K.held == i && !hand.held) K.held = -1;
        if (K.held == i) { t->y = K.grab_y - (ui_mouse_y() - pic.y) / k; t->x = K.grab_x - (ui_mouse_x() - pic.x) / k; ui_cursor(CUR_MOVE); }
        if (hand.hover && ui_wheel() != 0) {                    /* the point under the mouse stays where it is */
            double my = ui_mouse_y() - pic.y - pic.h / 2.0, mx = ui_mouse_x() - pic.x - pic.w / 2.0;
            double to = CLAMP(t->zoom * pow(1.25, ui_wheel()), MIN(MIN((double)pic.w / t->pic.w, (double)pic.h / t->pic.h) / base, 1), 12);
            t->y += my / k - my / (base * to); t->x += mx / k - mx / (base * to);
            t->zoom = to; k = base * to;
            ui_use_wheel(); ui_refresh();
        }
        t->y = CLAMP(t->y, 0, t->pic.h); t->x = CLAMP(t->x, 0, t->pic.w);
        double a = ui_smooth(ui_since(t->born, 0.4));
        clip_push(pic);
        draw_picture(t, pic, k, a);
        double rad = CLAMP(4.5 * k, 2.2 * ui_scale, 13 * ui_scale), wide = CLAMP(0.45 * k, 0.9, 1.3) * ui_scale;
        int n = K.s.glint ? t->peaks : stage_count(t->peak, t->peaks, floor(K.s.threshold) + 1);          /* the brightest first */
        for (int m = 0; m < n; m++) {
            double x = pic.x + pic.w / 2.0 + (t->peak[m].x + 0.5 - t->x) * k, y = pic.y + pic.h / 2.0 + (t->peak[m].y + 0.5 - t->y) * k;
            if (x < pic.x - rad || y < pic.y - rad || x > pic.x + pic.w + rad || y > pic.y + pic.h + rad) continue;
            draw_ring(x, y, rad, wide, color_alpha(0xffffffff, 0.8 * a));
        }
        clip_pop();
        if (t->no_valley) {                                  /* Glint kept almost nothing: that says nothing about the image */
            Rect low = rect(pic.x, pic.y + pic.h - S(22), pic.w, S(22));
            draw_rect(low, 0xc0181b21);
            draw_text_in(low, "no clear gap between spots and background", FONT_SMALL, T.warn, ALIGN_CENTER);
        }
        char tip[200] = "Drag to move, wheel to zoom. The rings are the spots at this threshold.";
        if (K.s.glint) snprintf(tip, sizeof tip, "Drag to move, wheel to zoom. The rings are Glint's spots.\nIt put its cut at %.3f, from what is in this %s.", t->cut, t->part ? "part; for the whole image it can differ" : "image");
        if (hand.hover && K.held < 0) ui_tooltip(pic, tip);
    }
    ui_pop_id();
}
void check_draw(Rect r) {
    draw_rect(r, T.canvas);
    Rect in = rect(r.x + S(10), r.y + S(4), r.w - S(20), r.h - S(10)), head = cut_top(&in, S(26));
    cut_top(&in, S(2));
    Rect x = cut_right(&head, S(26));
    if (ui_button(x, "\xc3\x97##check", UI_FLAT)) { check_end(); ui_refresh(); return; }
    ui_tooltip(x, "Close this row");
    cut_right(&head, S(4));
    Rect b = cut_right(&head, S(64));
    if (ui_button(b, "Others", UI_FLAT | (A.jobs || pipeline_running() ? UI_DISABLED : 0))) { check_start(&K.s); return; }
    ui_tooltip(b, "Try three other images of this folder");
    char t[160];
    snprintf(t, sizeof t, "%s, threshold %g, in other images", K.s.channel, K.s.threshold);
    bool part = false;
    for (int i = 0; i < K.n; i++) part |= K.t[i].part;
    if (part) snprintf(t, sizeof t, "%s, Glint, in other images: the busiest %d x %d pixels", K.s.channel, K.s.part, K.s.part);
    else if (K.s.glint) snprintf(t, sizeof t, "%s, Glint, in other images", K.s.channel);
    draw_text_in(head, t, FONT_NORMAL, T.text_dim, ALIGN_LEFT);
    int n = K.n ? K.n : TILES, w = (in.w - (n - 1) * S(8)) / n;
    for (int i = 0; i < n; i++) {
        Rect tile = rect(in.x + i * (w + S(8)), in.y, w, in.h);
        if (i < K.n) draw_tile(i, tile); else draw_round(tile, S(6), T.panel);
    }
}
