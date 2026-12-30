/* view3d.c - see view3d.h.
   The stack is a box of light: along the line of sight through every pixel the brightest value of each channel is shown
   in its colour, with the contrast and balance it has in the flat image. Seen from above that is the maximum projection. Below it
   lies the flat picture (DIC, tint of the cells); the outlines of the cells go straight up from it as walls of glass. The
   masks are flat, so the walls say which spots are counted for a cell, not how high the cell is. Spots are drawn over it.
   The box is the part of the image in view. gl3d.c draws it on the graphics card; without one the processor does, coarser while it turns. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "app.h"
#include "cells.h"
#include "gl3d.h"
#include "stage.h"
#include "view3d.h"
#include "figure.h"

#define PI 3.14159265358979
enum { VOLUMES = 16, COARSE_SIDE = 1400 };
/* a channel as bytes: every plane made `1 << lod` times smaller, for looking from afar, and at full size once one zooms in */
typedef struct {
    const Layer *l; const void *p; double born; long as;      /* what it was made from */
    double lo, hi;                                         /* the values of bytes 0 and 255 */
    int lod, d, h, w, done, fine_done, fine_room;          /* planes that are there; fine_room: 1 has room, -1 none */
    u8 *table, *bytes, *most;                              /* value to byte; without a card: the bytes, and the largest one per column of blocks */
    double set_since;
    long used;
} Volume;
enum { BLOCK = 8 };

static struct {
    double yaw, tilt, height;                              /* height: 1 = true proportions */
    double from[3], to[3], since, seconds;                 /* turns by itself: yaw, tilt, room. since 0: not */
    double room;                                           /* the zoom, as a share of that of the flat image */
    double spin_yaw, spin_tilt, spin_t, swing_since;
    bool in, leaving, dragging, moved, panning, swing, busy;
    double drag_x, drag_y, press_x, press_y, drag_t, hint_since;
    Tool tool;
    Volume vol[VOLUMES];
    struct { int x0, y0, w, h; long as; } part;            /* of the image that is loaded at full size */
    long frame, looks, as;
    u32 walls_key;
    bool pictures;                                         /* floor and walls are there */
    u32 *flat[4], *walls[4];                               /* without a card: with smaller copies */
    int pw, ph;
    double cost;                              /* seconds for a picture at full resolution */
    u32 *px; int px_cap;
    Scene shown; double shown_scale; u32 shown_key, shown_as;
    double left_at;
    bool said;
} V = { .height = 1, .room = 1 };

/* ================================================================================== the camera */
typedef struct {
    double cx, cy, zoom, tx, ty, tz, c, s, ct, st, p, open;     /* middle of the canvas; the point of the image there; turn; perspective; how far it is open (0 from above .. 1) */
    double zs, top, x0, y0, x1, y1;                        /* one plane in pixels; height of the stack; the part that is drawn */
    double near_d, far_d, cue;
} Cam;
static Cam cam;

static double smooth(double a, double b, double x) { x = CLAMP((x - a) / (b - a), 0, 1); return x * x * (3 - 2 * x); }
static double plane_height(const Viewer *v) { return (v->voxel_z > 0 && v->voxel_xy > 0 ? v->voxel_z / v->voxel_xy : 200.0 / 65) * V.height; }
static double swing_now(void) { return V.swing ? 0.26 * sin((ui_time() - V.swing_since) * 2 * PI / 6.5) : 0; }
static Cam camera(const Viewer *v, Rect r, double yaw, double tilt) {
    Cam c = { .cx = r.x + r.w / 2.0, .cy = r.y + r.h / 2.0, .zoom = v->zoom, .c = cos(yaw), .s = sin(yaw), .ct = cos(tilt), .st = sin(tilt) };
    c.tx = v->ox + r.w / 2.0 / v->zoom; c.ty = v->oy + r.h / 2.0 / v->zoom;
    c.zs = plane_height(v); c.top = c.zs * v->nz; c.tz = c.top / 2;
    c.open = smooth(0, 0.6, tilt);
    double side = MIN(r.w, r.h) / v->zoom;
    c.p = 0.34 * c.open / side;
    /* seen from above everything that fits the canvas; turned, the square that was in view in the flat image */
    double ax = r.w / 2.0 / v->zoom * (1 - c.open) + side / 2 * c.open * V.room * 0.98, ay = r.h / 2.0 / v->zoom * (1 - c.open) + side / 2 * c.open * V.room * 0.98;
    c.x0 = MAX(c.tx - ax, 0); c.x1 = MIN(c.tx + ax, v->w); c.y0 = MAX(c.ty - ay, 0); c.y1 = MIN(c.ty + ay, v->h);
    c.near_d = -1e9; c.far_d = 1e9;
    for (int i = 0; i < 8; i++) {
        double d = ((i & 1 ? c.x1 : c.x0) - c.tx) * c.s * c.st + ((i & 2 ? c.y1 : c.y0) - c.ty) * c.c * c.st + ((i & 4 ? c.top : 0) - c.tz) * c.ct;
        c.near_d = MAX(c.near_d, d); c.far_d = MIN(c.far_d, d);
    }
    if (c.near_d - c.far_d < 1e-3) c.near_d = c.far_d + 1e-3;
    c.cue = 0.45 * c.open;
    return c;
}
/* where a point of the stack lies in the window; returns how near it is */
static double place(const Cam *c, double x, double y, double z, double *sx, double *sy, double *size) {
    double rx = x - c->tx, ry = y - c->ty, rz = z - c->tz, x1 = c->c * rx - c->s * ry, y1 = c->s * rx + c->c * ry;
    double d = y1 * c->st + rz * c->ct, f = 1 / MAX(1 - d * c->p, 0.05);
    *sx = c->cx + x1 * f * c->zoom; *sy = c->cy + (y1 * c->ct - rz * c->st) * f * c->zoom;
    if (size) *size = f;
    return d;
}
static void place_level(double x, double y, double level, double *sx, double *sy) {
    place(&cam, CLAMP(x, cam.x0, cam.x1), CLAMP(y, cam.y0, cam.y1), level * cam.top, sx, sy, NULL);
}
static double dim(const Cam *c, double d) { return 1 - c->cue * CLAMP((c->near_d - d) / (c->near_d - c->far_d), 0, 1); }
typedef struct { double o[3], d[3]; } Ray;
static Ray ray_at(const Cam *c, double mx, double my) {
    double u = (mx - c->cx) / c->zoom, w = (my - c->cy) / c->zoom, a = -u * c->p, b = -w * c->p;
    Ray r = { { c->tx + c->c * u + c->s * c->ct * w, c->ty - c->s * u + c->c * c->ct * w, c->tz - c->st * w },
              { c->s * c->st + c->c * a + c->s * c->ct * b, c->c * c->st - c->s * a + c->c * c->ct * b, c->ct - c->st * b } };
    return r;
}
/* the part of a ray inside the box */
static bool ray_box(const Cam *c, const Ray *r, double *from, double *to) {
    const double lo[3] = { c->x0, c->y0, 0 }, hi[3] = { c->x1, c->y1, c->top };
    double a = -1e30, b = 1e30;
    for (int i = 0; i < 3; i++) {
        double d = fabs(r->d[i]) < 1e-9 ? 1e-9 : r->d[i], p = (lo[i] - r->o[i]) / d, q = (hi[i] - r->o[i]) / d;
        a = MAX(a, MIN(p, q)); b = MIN(b, MAX(p, q));
    }
    *from = a; *to = b;
    return b > a;
}
double view3d_room(void) { return V.in ? V.room : 1; }
double view3d_turn(void) { return V.in ? V.yaw * 31 + V.tilt + 1000 : 0; }

/* the point of the image that a move of the mouse goes with: in the plane through the middle of the stack */
static void on_ground(const Cam *c, double u, double w, double *x, double *y) {
    double y1 = w / MAX(c->ct, 0.3);
    *x = c->c * u + c->s * y1; *y = -c->s * u + c->c * y1;
}
static void look_at(Viewer *v, double x, double y) {
    x = CLAMP(x, 0, v->w); y = CLAMP(y, 0, v->h);
    v->ox = x - v->canvas.w / 2.0 / v->zoom; v->oy = y - v->canvas.h / 2.0 / v->zoom;
}
bool view3d_zoom_at(Viewer *v, double factor, int mx, int my) {
    if (!V.in) return false;
    double z = CLAMP(v->zoom * factor, 0.02, 64), gx, gy;
    Cam c = camera(v, v->canvas, V.yaw, V.tilt);
    on_ground(&c, (mx - c.cx) / v->zoom, (my - c.cy) / v->zoom, &gx, &gy);
    double k = 1 - v->zoom / z;
    v->zoom = z;
    look_at(v, c.tx + gx * k, c.ty + gy * k);
    return true;
}
static void turn_to(double yaw, double tilt, double room, double seconds) {
    /* the short way round */
    double full = 2 * PI;
    V.yaw -= full * floor((V.yaw - yaw) / full + 0.5);
    V.from[0] = V.yaw; V.from[1] = V.tilt; V.from[2] = V.room;
    V.to[0] = yaw; V.to[1] = tilt; V.to[2] = room;
    V.spin_yaw = V.spin_tilt = 0;
    V.since = ui_time(); V.seconds = seconds;
}
/* turns to a view, and makes everything as much smaller than in the flat image as it takes to keep the corners in the window */
static double room_for(const Viewer *v, double yaw, double tilt) {
    Viewer t = *v;
    Rect r = v->canvas;
    double was = V.room, x = v->ox + r.w / 2.0 / v->zoom, y = v->oy + r.h / 2.0 / v->zoom, room = 1;
    for (; room > 0.55; room -= 0.02) {
        t.zoom = v->zoom / was * room;
        t.ox = x - r.w / 2.0 / t.zoom; t.oy = y - r.h / 2.0 / t.zoom;
        V.room = room;
        Cam c = camera(&t, r, yaw, tilt);
        bool fits = true;
        for (int i = 0; i < 8; i++) {
            double sx, sy;
            place(&c, i & 1 ? c.x1 : c.x0, i & 2 ? c.y1 : c.y0, i & 4 ? c.top : 0, &sx, &sy, NULL);
            if (sx < r.x + S(8) || sx > r.x + r.w - S(8) || sy < r.y + S(8) || sy > r.y + r.h - S(8)) fits = false;
        }
        if (fits) break;
    }
    V.room = was;
    return tilt < 0.05 ? 1 : room;
}
static void show_from(Viewer *v, double yaw, double tilt, double seconds) { turn_to(yaw, tilt, room_for(v, yaw, tilt), seconds); }
static void turn_by_itself(Viewer *v) {
    double t = ui_time();
    if (V.since) {
        double k = ui_motion ? CLAMP((t - V.since) / V.seconds, 0, 1) : 1, e = k < 0.5 ? 4 * k * k * k : 1 - 4 * (1 - k) * (1 - k) * (1 - k);
        V.yaw = V.from[0] + (V.to[0] - V.from[0]) * e; V.tilt = V.from[1] + (V.to[1] - V.from[1]) * e;
        double room = exp(log(V.from[2]) + (log(V.to[2]) - log(V.from[2])) * e), f = room / V.room;
        if (f != 1) {                                      /* the middle stays the middle */
            double x = v->ox + v->canvas.w / 2.0 / v->zoom, y = v->oy + v->canvas.h / 2.0 / v->zoom;
            v->zoom *= f; V.room = room;
            v->ox = x - v->canvas.w / 2.0 / v->zoom; v->oy = y - v->canvas.h / 2.0 / v->zoom;
        }
        if (k >= 1) V.since = 0;
        ui_moving();
    } else if (!V.dragging && (V.spin_yaw != 0 || V.spin_tilt != 0)) {      /* let go while turning: it runs out */
        double dt = CLAMP(t - V.spin_t, 0, 0.05), k = exp(-dt / 0.22);
        V.yaw += V.spin_yaw * dt; V.tilt = CLAMP(V.tilt + V.spin_tilt * dt, 0, PI / 2);
        V.spin_yaw *= k; V.spin_tilt *= k;
        if (hypot(V.spin_yaw, V.spin_tilt) < 0.03 || !ui_motion) V.spin_yaw = V.spin_tilt = 0;
        ui_moving();
    }
    V.spin_t = t;
    if (V.swing) ui_moving();
}

/* ================================================================================== the channels as bytes */
typedef struct { const Volume *m; int z, lod, y0, x0, w, h; u8 *out; } PlaneJob;
static void plane_rows(void *ctx, int band) {
    const PlaneJob *j = ctx;
    const Arr *a = &j->m->l->data;
    const u8 *table = j->m->table;
    int ya = band * 64, yb = MIN(ya + 64, j->h), k = 1 << j->lod;
    const u8 *src = arr_plane(*a, j->z);
    double lo = j->m->lo, f = 255 / (j->m->hi - lo);
    for (int y = ya; y < yb; y++) {
        u8 *out = j->out + (size_t)y * (size_t)j->w;
        if (!j->lod && a->type == U16) { const u16 *p = (const u16 *)src + (size_t)(j->y0 + y) * (size_t)a->w + j->x0; for (int x = 0; x < j->w; x++) out[x] = table[p[x]]; continue; }
        if (j->lod == 1 && a->type == U16) {
            const u16 *p = (const u16 *)src + (size_t)(2 * y) * (size_t)a->w, *q = p + a->w;
            for (int x = 0; x < j->w; x++) out[x] = table[((u32)p[2 * x] + p[2 * x + 1] + q[2 * x] + q[2 * x + 1] + 2) >> 2];
            continue;
        }
        for (int x = 0; x < j->w; x++) {
            double sum = 0;
            for (int b = 0; b < k; b++) for (int c = 0; c < k; c++) {
                size_t i = (size_t)(j->y0 + y * k + b) * (size_t)a->w + (size_t)(j->x0 + x * k + c);
                sum += a->type == U16 ? ((const u16 *)src)[i] : a->type == U8 ? src[i] : ((const float *)src)[i];
            }
            out[x] = (u8)(CLAMP((sum / (k * k) - lo) * f, 0, 255) + 0.5);
        }
    }
}
static u8 *plane_room;
static size_t plane_cap;
static const u8 *plane_bytes(const Volume *m, int z, int lod, int y0, int x0, int h, int w) {
    size_t n = (size_t)h * (size_t)w;
    if (plane_cap < n) { mem_free(plane_room); plane_room = NEW_RAW(u8, n); plane_cap = n; }
    PlaneJob j = { m, z, lod, y0, x0, w, h, plane_room };
    parallel_draw((h + 63) / 64, plane_rows, &j);
    return plane_room;
}
static void volume_free(Volume *m) {
    int slot = 2 * (int)(m - V.vol);
    if (gl3d_start()) { gl3d_volume_free(slot); gl3d_volume_free(slot + 1); }
    mem_free(m->table); mem_free(m->bytes); mem_free(m->most);
    memset(m, 0, sizeof *m);
}
/* the bytes cover a little more than the contrast limits, so that moving these shows at once */
static void volume_window(Volume *m) {
    const Layer *l = m->l;
    double span = l->hi > l->lo ? l->hi - l->lo : 1;
    m->lo = l->lo - 0.12 * span; m->hi = l->hi + 0.3 * span;
    if (l->range_hi > l->range_lo) { m->lo = MAX(m->lo, MIN(l->range_lo, l->lo)); m->hi = MIN(m->hi, MAX(l->range_hi, l->hi)); }
    if (m->hi <= m->lo) m->hi = m->lo + 1;
    if (!m->table) m->table = NEW_RAW(u8, 65536);
    for (int i = 0; i < 65536; i++) m->table[i] = (u8)(CLAMP((i - m->lo) * 255 / (m->hi - m->lo), 0, 255) + 0.5);
    m->done = 0; m->fine_done = 0; m->set_since = 0;
}
static Volume *volume_of(Viewer *v, const Layer *l) {
    Volume *oldest = NULL;
    for (int i = 0; i < VOLUMES; i++) {
        Volume *m = &V.vol[i];
        if (m->l == l && m->p == l->data.p && m->born == l->born && m->as == v->emptied) { m->used = V.frame; return m; }
        if (!oldest || (oldest->l && (!m->l || m->used < oldest->used))) oldest = m;
    }
    Volume *m = oldest;
    volume_free(m);
    m->l = l; m->p = l->data.p; m->born = l->born; m->as = v->emptied; m->used = V.frame;
    while (MAX(l->data.h, l->data.w) >> m->lod > COARSE_SIDE) m->lod++;
    m->d = l->data.d; m->h = l->data.h >> m->lod; m->w = l->data.w >> m->lod;
    volume_window(m);
    if (gl3d_start()) {
        if (!gl3d_volume(2 * (int)(m - V.vol), m->d, m->h, m->w)) { log_line("3D view: %s does not fit in the memory of the graphics card", l->name); m->done = -1; }
    } else {
        m->bytes = NEW_RAW(u8, (size_t)m->d * (size_t)m->h * (size_t)m->w);
        m->most = NEW(u8, (size_t)(m->h / BLOCK + 1) * (size_t)(m->w / BLOCK + 1));
    }
    return m;
}
static void most_of(Volume *m) {
    int bw = m->w / BLOCK + 1;
    memset(m->most, 0, (size_t)(m->h / BLOCK + 1) * (size_t)bw);
    for (int z = 0; z < m->d; z++) for (int y = 0; y < m->h; y++) {
        const u8 *p = m->bytes + ((size_t)z * (size_t)m->h + (size_t)y) * (size_t)m->w;
        u8 *q = m->most + (size_t)(y / BLOCK) * (size_t)bw;
        for (int x = 0; x < m->w; x++) if (p[x] > q[x / BLOCK]) q[x / BLOCK] = p[x];
    }
}
/* makes planes until the time is over; true: all of the coarse ones are there */
static bool volume_fill(Volume *m, double until) {
    if (m->done < 0) return true;
    int slot = 2 * (int)(m - V.vol);
    while (m->done < m->d) {
        const u8 *b = plane_bytes(m, m->done, m->lod, 0, 0, m->h, m->w);
        size_t n = (size_t)m->h * (size_t)m->w;
        if (m->bytes) memcpy(m->bytes + (size_t)m->done * n, b, n); else gl3d_plane(slot, m->done, b);
        if (++m->done == m->d && m->bytes) most_of(m);
        if (now() > until) break;
    }
    return m->done >= m->d;
}
/* The channels at full size, for the part of the image around the view: a few planes in every picture; the coarse ones are shown
   until all are there. A part, because a whole field can be more than the card takes (some take no more than 2048 pixels). */
static void fine_part(const Viewer *v, const Cam *c) {
    int x0 = (int)c->x0, y0 = (int)c->y0, x1 = (int)ceil(c->x1), y1 = (int)ceil(c->y1);
    if (V.part.w && V.part.as == v->emptied && x0 >= V.part.x0 && y0 >= V.part.y0 && x1 <= V.part.x0 + V.part.w && y1 <= V.part.y0 + V.part.h) return;
    int most = gl3d_most(), w = MIN(MIN(MAX((x1 - x0) * 3 / 2, 768), v->w), most), h = MIN(MIN(MAX((y1 - y0) * 3 / 2, 768), v->h), most);
    V.part.w = w; V.part.h = h; V.part.as = v->emptied;
    V.part.x0 = CLAMP((x0 + x1 - w) / 2, 0, v->w - w); V.part.y0 = CLAMP((y0 + y1 - h) / 2, 0, v->h - h);
    for (int i = 0; i < VOLUMES; i++) { V.vol[i].fine_done = 0; V.vol[i].fine_room = 0; }
}
static bool in_part(const Cam *c) { return V.part.w && c->x0 >= V.part.x0 && c->y0 >= V.part.y0 && c->x1 <= V.part.x0 + V.part.w && c->y1 <= V.part.y0 + V.part.h; }
static bool volume_fill_fine(Volume *m, double until) {
    if (!m->lod || m->bytes || m->fine_room < 0 || m->done < m->d) return true;
    int slot = 2 * (int)(m - V.vol) + 1;
    const Arr *a = &m->l->data;
    if (V.part.x0 + V.part.w > a->w || V.part.y0 + V.part.h > a->h) return true;
    if (!m->fine_room) {
        gl3d_volume_free(slot);
        double room = gl3d_free_bytes(), n = (double)m->d * V.part.h * V.part.w;
        m->fine_room = !V.busy && n < (room > 0 ? 0.45 * room : 4e8) && gl3d_volume(slot, m->d, V.part.h, V.part.w) ? 1 : -1;
        if (m->fine_room < 0) return true;
    }
    while (m->fine_done < m->d && now() < until) { gl3d_plane(slot, m->fine_done, plane_bytes(m, m->fine_done, 0, V.part.y0, V.part.x0, V.part.h, V.part.w)); m->fine_done++; }
    return m->fine_done >= m->d;
}
/* the limits were moved out of what the bytes hold, or so close together that the steps would show */
static void volume_follow(Volume *m) {
    const Layer *l = m->l;
    bool out = (l->lo < m->lo - 1e-9 && m->lo > l->range_lo) || (l->hi > m->hi + 1e-9 && m->hi < l->range_hi) || (l->hi - l->lo < 0.4 * (m->hi - m->lo) && m->hi - m->lo > 200);
    if (!out) { m->set_since = 0; return; }
    if (!m->set_since) m->set_since = now();
    if (ui_mouse_down(0) && now() - m->set_since < 1e9 && m->done >= m->d) { ui_wake_in(0.1); return; }      /* the slider is still held */
    volume_window(m);
    volume_fill(m, now() + 1);
}

/* ================================================================================== the floor and the walls */
typedef struct { const Viewer *v; u32 *out, *tmp; int pass; } WallJob;
static void wall_rows(void *ctx, int band) {
    WallJob *j = ctx;
    int w = j->v->w, h = j->v->h, ya = band * 32, yb = MIN(ya + 32, h);
    if (j->pass == 0) {
        for (int y = ya; y < yb; y++) {
            u32 *out = j->out + (size_t)y * (size_t)w;
            memset(out, 0, sizeof(u32) * (size_t)w);
            for (int i = 0; i < j->v->layers.n; i++) {
                const Layer *l = j->v->layers.v[i];
                if (l->kind != LAYER_LABELS || !l->visible || l->opacity <= 0 || !l->data.p || l->data.d > 1 || y >= l->data.h) continue;
                int lw = l->data.w, lh = l->data.h, n = MIN(lw, w), alpha = MIN((int)(l->opacity * 256) * 2 + 110, 255);
                const u8 *p8 = l->data.type == U8 ? (const u8 *)l->data.p + (size_t)y * (size_t)lw : NULL;
                const i32 *p32 = p8 ? NULL : (const i32 *)l->data.p + (size_t)y * (size_t)lw;
#define AT(dy, x) (p8 ? (i32)p8[(x) + (dy) * lw] : p32[(x) + (dy) * lw])
                for (int x = 0; x < n; x++) {
                    i32 q = AT(0, x);
                    if (!q || (l->colors == COLORS_BUDS && q != 1)) continue;
                    if (!((x > 0 && AT(0, x - 1) != q) || (x + 1 < lw && AT(0, x + 1) != q) || (y > 0 && AT(-1, x) != q) || (y + 1 < lh && AT(1, x) != q))) continue;
                    Color c = l->colors == COLORS_BUDS ? 0xffff0000 : viewer_label_color(q);
                    u32 r = (c >> 16 & 255) * (u32)alpha / 255, g = (c >> 8 & 255) * (u32)alpha / 255, b = (c & 255) * (u32)alpha / 255;
                    out[x] = (u32)alpha << 24 | r << 16 | g << 8 | b;
                }
#undef AT
            }
        }
        return;
    }
    /* softened, so that the steps of the pixels do not show in the walls */
    static const u32 k[5] = { 1, 4, 6, 4, 1 };
    int step = j->pass == 1 ? 1 : w;
    for (int y = ya; y < yb; y++) {
        const u32 *in = (j->pass == 1 ? j->out : j->tmp) + (size_t)y * (size_t)w;
        u32 *out = (j->pass == 1 ? j->tmp : j->out) + (size_t)y * (size_t)w;
        bool inner = j->pass == 1 || (y >= 2 && y < h - 2);
        for (int x = 0; x < w; x++) {
            out[x] = 0;
            if (!inner || (step == 1 && (x < 2 || x >= w - 2))) continue;
            const u32 *p = in + x - 2 * (ptrdiff_t)step;
            if (!(p[0] | p[step] | p[2 * step] | p[3 * step] | p[4 * step])) continue;
            u32 ag = 0, rb = 0;
            for (int i = 0; i < 5; i++) { u32 q = p[i * (ptrdiff_t)step]; ag += (q >> 8 & 0xff00ff) * k[i]; rb += (q & 0xff00ff) * k[i]; }
            out[x] = (ag << 4 & 0xff00ff00) | (rb >> 4 & 0xff00ff);
        }
    }
}
static u32 walls_key(const Viewer *v) {
    u32 k = 2166136261u;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (l->kind != LAYER_LABELS || !l->visible) continue;
        k = (k ^ (u32)(uintptr_t)l->data.p ^ (u32)(l->opacity * 1000) ^ (u32)i << 20) * 16777619u;
    }
    return (k ^ (u32)v->edits) * 16777619u ^ (u32)v->emptied;
}
static void smaller_copies(u32 *p[4], int w, int h) {
    for (int m = 1; m < 4; m++) {
        int mw = MAX(w / 2, 1), mh = MAX(h / 2, 1);
        mem_free(p[m]);
        p[m] = NEW_RAW(u32, (size_t)mw * (size_t)mh);
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            const u32 *q = p[m - 1] + (size_t)MIN(2 * y, h - 1) * (size_t)w + MIN(2 * x, w - 1);
            u32 a = q[0], b = 2 * x + 1 < w ? q[1] : a, c = 2 * y + 1 < h ? q[w] : a, d = 2 * x + 1 < w && 2 * y + 1 < h ? q[w + 1] : a;
            u32 rb = (a & 0xff00ff) + (b & 0xff00ff) + (c & 0xff00ff) + (d & 0xff00ff), ag = (a >> 8 & 0xff00ff) + (b >> 8 & 0xff00ff) + (c >> 8 & 0xff00ff) + (d >> 8 & 0xff00ff);
            p[m][(size_t)y * (size_t)mw + (size_t)x] = (rb >> 2 & 0xff00ff) | (ag << 6 & 0xff00ff00);
        }
        w = mw; h = mh;
    }
}
static int stacks_and_floor(Viewer *v, StackLook *look) {
    bool same = V.pictures && V.looks == v->looks && V.as == v->emptied && V.pw == v->w && V.ph == v->h;
    if (same) return viewer_flat_picture(v, NULL, look, SCENE_CHANNELS);
    size_t n = (size_t)v->w * (size_t)v->h;
    bool card = gl3d_start();
    u32 *flat = NEW_RAW(u32, n);
    int count = viewer_flat_picture(v, flat, look, SCENE_CHANNELS);
    if (card) { gl3d_picture(GL3D_FLOOR, v->w, v->h, flat); mem_free(flat); }
    else { mem_free(V.flat[0]); V.flat[0] = flat; smaller_copies(V.flat, v->w, v->h); }
    u32 key = walls_key(v);
    if (!V.pictures || key != V.walls_key || V.pw != v->w || V.ph != v->h) {
        WallJob j = { .v = v, .out = NEW_RAW(u32, n), .tmp = NEW_RAW(u32, n) };
        for (j.pass = 0; j.pass < 3; j.pass++) parallel_draw((v->h + 31) / 32, wall_rows, &j);
        mem_free(j.tmp);
        if (card) { gl3d_picture(GL3D_WALLS, v->w, v->h, j.out); mem_free(j.out); }
        else { mem_free(V.walls[0]); V.walls[0] = j.out; smaller_copies(V.walls, v->w, v->h); }
        V.walls_key = key;
    }
    V.pictures = true; V.looks = v->looks; V.as = v->emptied; V.pw = v->w; V.ph = v->h;
    V.shown_key++;
    return count;
}

static void forget(void) {
    for (int i = 0; i < VOLUMES; i++) if (V.vol[i].l) volume_free(&V.vol[i]);
    if (V.pictures && gl3d_start()) gl3d_forget();
    for (int i = 0; i < 4; i++) { mem_free(V.flat[i]); mem_free(V.walls[i]); V.flat[i] = V.walls[i] = NULL; }
    V.pictures = false;
}

/* ================================================================================== the picture without a card */
typedef struct {
    const Scene *s; int w, h, whole, rows, first;      /* h: up to this row; whole: rows of the whole picture */ u32 *out;
    struct { const Volume *m; bool fine; int lod, h, w; double bw; u8 bright[1024]; } ch[SCENE_CHANNELS];      /* bright: byte (times the dimming) to brightness */
    const u32 *flat, *walls; int flat_lod, wall_lod;
} CpuJob;
static inline float fine_at(const Volume *m, size_t i) {
    const Arr *a = &m->l->data;
    return a->type == U16 ? m->table[((const u16 *)a->p)[i]] : ((const u8 *)a->p)[i];
}
static inline float sample(const Volume *m, bool fine, int d, int h, int w, float x, float y, float z) {      /* in voxels, 0 = middle of the first */
    x = CLAMP(x, 0, w - 1.001f); y = CLAMP(y, 0, h - 1.001f); z = CLAMP(z, 0, d - 1.001f);
    int ix = (int)x, iy = (int)y, iz = (int)z;
    float fx = x - ix, fy = y - iy, fz = z - iz, e[8];
    size_t i = ((size_t)iz * (size_t)h + (size_t)iy) * (size_t)w + (size_t)ix, dy = h > 1 ? (size_t)w : 0, dx = w > 1, dz = d > 1 ? (size_t)h * (size_t)w : 0;
    if (fine) for (int k = 0; k < 8; k++) e[k] = fine_at(m, i + (k & 1 ? dx : 0) + (k & 2 ? dy : 0) + (k & 4 ? dz : 0));
    else { const u8 *p = m->bytes + i, *q = p + dz; e[0] = p[0]; e[1] = p[dx]; e[2] = p[dy]; e[3] = p[dy + dx]; e[4] = q[0]; e[5] = q[dx]; e[6] = q[dy]; e[7] = q[dy + dx]; }
    float a = e[0] + (e[1] - e[0]) * fx, b = e[2] + (e[3] - e[2]) * fx, c = e[4] + (e[5] - e[4]) * fx, g = e[6] + (e[7] - e[6]) * fx;
    a += (b - a) * fy; c += (g - c) * fy;
    return a + (c - a) * fz;
}
static void cpu_rows(void *ctx, int band) {
    const CpuJob *j = ctx;
    const Scene *s = j->s;
    int ya = j->first + band * j->rows, yb = MIN(ya + j->rows, j->h);
    double unit = s->w / (j->w * s->zoom);
    for (int y = ya; y < yb; y++) for (int x = 0; x < j->w; x++) {
        float u = (float)((x + 0.5 - j->w / 2.0) * unit), w = (float)((y + 0.5 - j->whole / 2.0) * unit), o[3], d[3], t0 = -1e30f, t1 = 1e30f, len = 0;
        for (int i = 0; i < 3; i++) {
            o[i] = s->o[i] + u * s->ou[i] + w * s->ov[i]; d[i] = s->d[i] + u * s->du[i] + w * s->dv[i];
            if (fabsf(d[i]) < 1e-6f) d[i] = 1e-6f;
            float a = (s->box0[i] - o[i]) / d[i], b = (s->box1[i] - o[i]) / d[i];
            t0 = MAX(t0, MIN(a, b)); t1 = MIN(t1, MAX(a, b)); len += d[i] * d[i];
        }
        float sum[3] = { s->back[0], s->back[1], s->back[2] };
        if (t1 > t0) {
            len = sqrtf(len) * (t1 - t0);
            int count = CLAMP((int)ceilf(len / s->step - 0.01f), 1, 2000);
            float dt = (t1 - t0) / (float)count, dl = len / (float)count, left = 1, glass[3] = {0}, most[SCENE_CHANNELS] = {0};
            float f = 1 - s->cue * (s->near_t - (t1 - 0.5f * dt)) / (s->near_t - s->far_t), df = -s->cue * dt / (s->near_t - s->far_t);
            for (int i = 0; i < count; i++, f += df) {
                float t = t1 - (i + 0.5f) * dt, px = o[0] + t * d[0], py = o[1] + t * d[1], pz = o[2] + t * d[2];
                for (int k = 0; k < s->n; k++) {
                    const Volume *m = j->ch[k].m;
                    float cx = px / (float)(1 << m->lod), cy = py / (float)(1 << m->lod);
                    int bx = CLAMP((int)cx, 0, m->w - 1) / BLOCK, by = CLAMP((int)cy, 0, m->h - 1) / BLOCK;
                    /* nothing brighter in this column (nor just beside it, for the samples between two blocks) */
                    float reach = ((float)m->most[by * (m->w / BLOCK + 1) + bx] * s->ch[k].a / 255 + s->ch[k].b) * f;
                    if (reach * 1.02f <= most[k] || reach <= 0) continue;
                    float q = j->ch[k].fine ? sample(m, true, m->d, j->ch[k].h, j->ch[k].w, px - 0.5f, py - 0.5f, pz / s->size[2] * m->d - 0.5f)
                                            : sample(m, false, m->d, m->h, m->w, cx - 0.5f, cy - 0.5f, pz / s->size[2] * m->d - 0.5f);
                    q = (q / 255 * s->ch[k].a + s->ch[k].b) * f;
                    if (q > most[k]) most[k] = q;
                }
                if (s->wall > 0) {
                    int wx = (int)px >> j->wall_lod, wy = (int)py >> j->wall_lod, ww = MAX((int)s->size[0] >> j->wall_lod, 1), wh = MAX((int)s->size[1] >> j->wall_lod, 1);
                    u32 c = j->walls[(size_t)CLAMP(wy, 0, wh - 1) * (size_t)ww + (size_t)CLAMP(wx, 0, ww - 1)];
                    if (c >> 24) {
                        float a = (float)(c >> 24) / 255, take = 1 - expf(-s->wall_dense * (pz > s->size[2] - s->rim ? 3.5f : 1 - 0.75f * pz / s->size[2]) * a * dl), g = left * take * f / a / 255;
                        glass[0] += g * (float)(c >> 16 & 255); glass[1] += g * (float)(c >> 8 & 255); glass[2] += g * (float)(c & 255);
                        left *= 1 - take;
                    }
                }
            }
            float tg = -o[2] / d[2], gx = o[0] + tg * d[0], gy = o[1] + tg * d[1];
            if (gx >= s->box0[0] && gx <= s->box1[0] && gy >= s->box0[1] && gy <= s->box1[1]) {
                int fw = MAX((int)s->size[0] >> j->flat_lod, 1), fh = MAX((int)s->size[1] >> j->flat_lod, 1);
                float ax = CLAMP(gx / (float)(1 << j->flat_lod) - 0.5f, 0, fw - 1.001f), ay = CLAMP(gy / (float)(1 << j->flat_lod) - 0.5f, 0, fh - 1.001f);
                int ix = (int)ax, iy = (int)ay;
                const u32 *p = j->flat + (size_t)iy * (size_t)fw + ix, *q = fh > 1 ? p + fw : p;
                ax -= ix; ay -= iy;
                for (int i = 0; i < 3; i++) {
                    int sh = 16 - 8 * i;
                    float a = (float)(p[0] >> sh & 255) * (1 - ax) + (float)(p[fw > 1] >> sh & 255) * ax, b = (float)(q[0] >> sh & 255) * (1 - ax) + (float)(q[fw > 1] >> sh & 255) * ax;
                    sum[i] = (a + (b - a) * ay) / 255 + s->ground[i];
                }
            }
            for (int i = 0; i < 3; i++) sum[i] += s->wall * (sum[i] * left + glass[i] - sum[i]);
            for (int k = 0; k < s->n; k++) {
                float b = CLAMP(most[k], 0, 1), over = s->ch[k].over;
                if (s->ch[k].bend != 1) b = powf(b, s->ch[k].bend);
                for (int i = 0; i < 3; i++) sum[i] = (over > 0 ? MIN(sum[i], 1) * (1 - over) : sum[i]) + b * s->ch[k].rgb[i];
            }
        }
        j->out[(size_t)y * (size_t)j->w + (size_t)x] = (u32)(MIN(sum[0], 1) * 255 + 0.5f) << 16 | (u32)(MIN(sum[1], 1) * 255 + 0.5f) << 8 | (u32)(MIN(sum[2], 1) * 255 + 0.5f);
    }
}
typedef struct { const u32 *in; int iw, ih; u32 *out; int w, h; } GrowJob;
static void grow_rows(void *ctx, int band) {
    const GrowJob *j = ctx;
    for (int y = band * 32; y < MIN(band * 32 + 32, j->h); y++) {
        int fy = CLAMP((int)(((y + 0.5) * j->ih / j->h - 0.5) * 256), 0, (j->ih - 1) * 256), iy = MIN(fy >> 8, MAX(j->ih - 2, 0)), ay = fy - (iy << 8);
        const u32 *p = j->in + (size_t)iy * (size_t)j->iw, *q = j->ih > 1 ? p + j->iw : p;
        for (int x = 0; x < j->w; x++) {
            int fx = CLAMP((int)(((x + 0.5) * j->iw / j->w - 0.5) * 256), 0, (j->iw - 1) * 256), ix = MIN(fx >> 8, MAX(j->iw - 2, 0)), ax = fx - (ix << 8), e = j->iw > 1;
            u32 rb = 0, g = 0;
            const u32 c[4] = { p[ix], p[ix + e], q[ix], q[ix + e] };
            const int k[4] = { (256 - ax) * (256 - ay) >> 8, ax * (256 - ay) >> 8, (256 - ax) * ay >> 8, ax * ay >> 8 };
            for (int i = 0; i < 4; i++) { rb += (c[i] & 0xff00ff) * (u32)k[i] >> 8 & 0xff00ff; g += (c[i] & 0x00ff00) * (u32)k[i] >> 8 & 0x00ff00; }
            j->out[(size_t)y * (size_t)j->w + (size_t)x] = rb | g;
        }
    }
}
static const Volume *scene_volume[SCENE_CHANNELS];
static void cpu_draw(const Scene *s, double scale, u32 *out, int first, int last) {      /* scale 1: only the rows first..last - 1 */
    CpuJob *j = NEW(CpuJob, 1);
    j->s = s;
    j->w = CLAMP((int)(s->w * scale + 0.5), 1, s->w); j->h = CLAMP((int)(s->h * scale + 0.5), 1, s->h);
    j->whole = j->h;
    double pixel = s->w / (j->w * s->zoom);                /* of the image, per pixel that is worked out */
    int lod = pixel >= 6 ? 3 : pixel >= 3 ? 2 : pixel >= 1.5 ? 1 : 0;
    j->flat_lod = j->wall_lod = lod; j->flat = V.flat[lod]; j->walls = V.walls[lod];
    for (int k = 0; k < s->n; k++) {
        const Volume *m = scene_volume[k];
        j->ch[k].m = m; j->ch[k].h = m->l->data.h; j->ch[k].w = m->l->data.w;
        j->ch[k].fine = m->lod && pixel < 0.75 * (1 << m->lod) && m->l->data.type == U16;
    }
    bool small = j->w < s->w || j->h < s->h;
    j->out = small ? NEW_RAW(u32, (size_t)j->w * (size_t)j->h) : out;
    j->rows = 4;
    if (!small) { j->first = first; j->h = last; }
    parallel_draw(((small ? j->h : last - first) + 3) / 4, cpu_rows, j);
    if (small) {
        GrowJob g = { j->out, j->w, j->h, out, s->w, s->h };
        parallel_draw((s->h + 31) / 32, grow_rows, &g);
        mem_free(j->out);
    }
    mem_free(j);
}

/* ================================================================================== putting it together */
/* true: the channels that are shown are there, coarse at least */
static bool make_ready(const StackLook *look, int n, Viewer *v, const Cam *c, double seconds, bool still) {
    double until = now() + seconds;
    bool all = true;
    for (int k = 0; k < n; k++) {
        Volume *m = volume_of(v, look[k].layer);
        if (m->done >= m->d) volume_follow(m);
        if (!volume_fill(m, all ? until : 0)) all = false;
    }
    if (all && still && gl3d_start() && v->zoom * 2 > 1.1) {
        fine_part(v, c);
        for (int k = 0; k < n; k++) if (!volume_fill_fine(volume_of(v, look[k].layer), now() + seconds)) { ui_moving(); break; }
    }
    if (!all) ui_moving();
    return all;
}
static Scene scene_of(Viewer *v, const Cam *c, int w, int h, const StackLook *look, int n) {
    Scene s = { .w = w, .h = h, .zoom = c->zoom };
    double o[3] = { c->tx, c->ty, c->tz }, ou[3] = { c->c, -c->s, 0 }, ov[3] = { c->s * c->ct, c->c * c->ct, -c->st }, d[3] = { c->s * c->st, c->c * c->st, c->ct };
    for (int i = 0; i < 3; i++) {
        s.o[i] = (float)o[i]; s.ou[i] = (float)ou[i]; s.ov[i] = (float)ov[i]; s.d[i] = (float)d[i];
        s.du[i] = (float)(-c->p * ou[i]); s.dv[i] = (float)(-c->p * ov[i]);
        s.back[i] = (float)(T.canvas >> (16 - 8 * i) & 255) / 255;
        s.ground[i] = (float)((0.035 + 0.01 * i) * c->open);
    }
    s.box0[0] = (float)c->x0; s.box0[1] = (float)c->y0; s.box1[0] = (float)c->x1; s.box1[1] = (float)c->y1; s.box1[2] = (float)c->top;
    s.size[0] = (float)v->w; s.size[1] = (float)v->h; s.size[2] = (float)c->top;
    s.near_t = (float)c->near_d; s.far_t = (float)c->far_d; s.cue = (float)c->cue;
    bool fine = true;
    int lod = 0;
    for (int k = 0; k < n && s.n < SCENE_CHANNELS; k++) {
        const Volume *m = volume_of(v, look[k].layer);
        if (m->done < m->d) continue;
        lod = MAX(lod, m->lod);
        if (m->lod && !(m->bytes ? m->l->data.type == U16 : m->fine_done >= m->d && in_part(c))) fine = false;      /* the processor reads the stack itself */
    }
    fine = fine && c->zoom * (1 << lod) > 1.1;
    bool part = fine && lod && gl3d_start();
    s.part0[0] = part ? (float)V.part.x0 : 0; s.part0[1] = part ? (float)V.part.y0 : 0;
    s.part[0] = part ? (float)V.part.w : s.size[0]; s.part[1] = part ? (float)V.part.h : s.size[1]; s.part[2] = s.size[2];
    for (int k = 0; k < n && s.n < SCENE_CHANNELS; k++) {
        const Volume *m = volume_of(v, look[k].layer);
        if (m->done < m->d) continue;
        double span = look[k].hi > look[k].lo ? look[k].hi - look[k].lo : 1;
        scene_volume[s.n] = m;
        s.ch[s.n].slot = 2 * (int)(m - V.vol) + (m->lod && fine);
        s.ch[s.n].a = (float)((m->hi - m->lo) / span); s.ch[s.n].b = (float)((m->lo - look[k].lo) / span); s.ch[s.n].bend = (float)look[k].bend;
        s.ch[s.n].over = look[k].over ? (float)look[k].opacity : 0;
        for (int i = 0; i < 3; i++) s.ch[s.n].rgb[i] = (float)((look[k].color >> (16 - 8 * i) & 255) / 255.0 * look[k].opacity);
        s.n++;
    }
    /* close enough together to miss nothing: some samples per plane, and about one per voxel sideways. From above the middle of
       every plane is met, so that the picture is the maximum projection */
    double voxel = MAX(fine ? 1 : 1 << lod, 0.5 / c->zoom);
    s.step = (float)MIN(c->zs / (c->zs > 5 * voxel ? 5 : 3) / MAX(c->ct, 1e-3), 1.25 * voxel / MAX(c->st, 1e-3));
    s.wall = (float)smooth(0.03, 0.5, asin(CLAMP(c->st, 0, 1)));
    s.wall_dense = (float)(0.085 * MIN(c->zoom, 6) / 1.5);
    s.rim = (float)MIN(2.2 / c->zoom, c->top / 6);
    s.wall_lod = (float)MAX(log2(1 / c->zoom), 0);
    return s;
}
static void scene_draw(const Scene *s, double scale, u32 *out) {
    if (gl3d_start()) {
        static bool failed;
        if (!gl3d_draw(s, scale, out) && !failed) { failed = true; log_line("3D view: the graphics card did not finish a picture"); }
    } else cpu_draw(s, scale, out, 0, s->h);
}
bool view3d_picture(Viewer *v, int w, int h, double yaw, double tilt, u32 *out, bool card, double *seconds) {
    if (gl3d_start() != card) return false;
    StackLook look[SCENE_CHANNELS];
    V.frame++;
    int n = stacks_and_floor(v, look);
    Cam c = camera(v, rect(0, 0, w, h), yaw, tilt);
    make_ready(look, n, v, &c, 1000, true);
    Scene s = scene_of(v, &c, w, h, look, n);
    double t = now();
    scene_draw(&s, 1, out);
    *seconds = now() - t;
    return true;
}

/* ---- the spots, as small balls (the counted ones) and rings (the detected ones) ---- */
typedef struct { float x, y, r, alpha, light; Color c; const Layer *l; int k; } Ball;
typedef struct { const Ball *v; const int *order; int n; Rect cl; u32 *px; int pw, bands; } BallJob;
static void ball_band(void *ctx, int band) {
    const BallJob *j = ctx;
    int ya = j->cl.y + (int)((i64)j->cl.h * band / j->bands), yb = j->cl.y + (int)((i64)j->cl.h * (band + 1) / j->bands), xa = j->cl.x, xb = j->cl.x + j->cl.w;
    float line = (float)MAX(1.3 * ui_scale, 1), edge = (float)(0.8 * ui_scale);
    for (int i = 0; i < j->n; i++) {
        const Ball *b = &j->v[j->order[i]];
        float R = b->r + line + edge + 1;
        if (b->y + R < ya || b->y - R >= yb || b->x + R < xa || b->x - R >= xb) continue;
        bool ring = b->l->symbol != SYM_DOT;
        float cr = (float)(b->c >> 16 & 255) * b->light, cg = (float)(b->c >> 8 & 255) * b->light, cb = (float)(b->c & 255) * b->light;
        for (int y = MAX((int)(b->y - R), ya); y <= MIN((int)(b->y + R), yb - 1); y++) for (int x = MAX((int)(b->x - R), xa); x <= MIN((int)(b->x + R), xb - 1); x++) {
            float dx = x + 0.5f - b->x, dy = y + 0.5f - b->y, d = sqrtf(dx * dx + dy * dy), dark, on, shade = 1, shine = 0;
            if (ring) {
                float out = fabsf(d - b->r);
                on = CLAMP(line / 2 + 0.5f - out, 0, 1); dark = CLAMP(line / 2 + edge + 0.5f - out, 0, 1) * 0.35f;
            } else {
                on = CLAMP(b->r - d + 0.5f, 0, 1); dark = CLAMP(b->r + edge - d + 0.5f, 0, 1) * 0.55f;
                if (b->r > 2) {                            /* lit from the upper left */
                    float nx = dx / b->r, ny = dy / b->r, nz = sqrtf(MAX(1 - nx * nx - ny * ny, 0)), l = MAX(-0.42f * nx - 0.58f * ny + 0.70f * nz, 0), h = MAX(-0.23f * nx - 0.32f * ny + 0.92f * nz, 0);
                    shade = 0.42f + 0.68f * l;
                    h *= h; h *= h; h *= h; h *= h;
                    shine = 150 * h * h * MIN((b->r - 2) / 3, 1) * b->light;
                }
            }
            if (dark <= 0 && on <= 0) continue;
            u32 *p = j->px + (size_t)y * (size_t)j->pw + x;
            float m = 1 - dark * b->alpha, a = on * b->alpha;
            float r = (float)(*p >> 16 & 255) * m, g = (float)(*p >> 8 & 255) * m, l = (float)(*p & 255) * m;
            r += (MIN(cr * shade + shine, 255) - r) * a; g += (MIN(cg * shade + shine, 255) - g) * a; l += (MIN(cb * shade + shine, 255) - l) * a;
            *p = (u32)(r + 0.5f) << 16 | (u32)(g + 0.5f) << 8 | (u32)(l + 0.5f);
        }
    }
}
static struct { Ball *v; int n, cap; } balls;
static int balls_draw(Viewer *v, const Cam *c, Rect r, bool hover) {      /* the one under the mouse, or -1 */
    balls.n = 0;
    static struct { u16 *v; int n, cap; } depth;
    depth.n = 0;
    for (int i = 0; i < v->layers.n; i++) {
        const Layer *l = v->layers.v[i];
        if (!l->visible || l->opacity <= 0 || l->kind != LAYER_POINTS || !l->has_z) continue;
        if (l->quiet && l != v->selected) continue;         /* the rings of the detection: the balls lie in the same places */
        double strength = l->opacity;
        if (strength <= 0) continue;
        for (int k = 0; k < l->points.n; k++) {
            const VPoint *p = &l->points.v[k];
            double x, y, f;
            if (p->x + 0.5 < c->x0 || p->x + 0.5 > c->x1 || p->y + 0.5 < c->y0 || p->y + 0.5 > c->y1) continue;
            double d = place(c, p->x + 0.5, p->y + 0.5, (p->z + 0.5) * c->zs, &x, &y, &f), half = p->size * c->zoom * f / 2;
            double rad = l->symbol == SYM_DOT ? CLAMP(half * 0.34, 1.35 * ui_scale, 8 * ui_scale) : l->symbol == SYM_RING ? MAX(half, 4.5 * ui_scale) : CLAMP(half, 4 * ui_scale, 16 * ui_scale);
            if (x < r.x - rad || x > r.x + r.w + rad || y < r.y - rad || y > r.y + r.h + rad) continue;
            Ball b = { (float)x, (float)y, (float)rad, (float)(strength * (p->color >> 24) / 255.0), (float)dim(c, d), p->color, l, k };
            PUSH(balls, b);
            u16 q = (u16)(CLAMP((d - c->far_d) / (c->near_d - c->far_d), 0, 1) * 4095);
            PUSH(depth, q);
        }
    }
    if (!balls.n) return -1;
    /* far ones first */
    int *at = NEW(int, 4097), *order = NEW_RAW(int, balls.n);
    for (int i = 0; i < balls.n; i++) at[depth.v[i] + 1]++;
    for (int i = 0; i < 4096; i++) at[i + 1] += at[i];
    for (int i = 0; i < balls.n; i++) order[at[depth.v[i]]++] = i;
    BallJob j = { .v = balls.v, .order = order, .n = balls.n, .cl = clip_now(), .bands = balls.n < 200 ? 1 : MIN(cpu_count(), 16) };
    j.px = ui_pixels(&j.pw);
    parallel_draw(j.bands, ball_band, &j);
    int hit = -1;
    double best = 7 * ui_scale;
    if (hover) for (int i = 0; i < balls.n; i++) {
        const Ball *b = &balls.v[order[i]];
        double d = hypot(ui_mouse_x() - b->x, ui_mouse_y() - b->y);
        if (d <= MAX(b->r, 3 * ui_scale) + 2 * ui_scale && d <= best + 0.5) { best = d; hit = order[i]; }
    }
    mem_free(at); mem_free(order);
    return hit;
}

/* ---- what else lies over the picture ---- */
static void edge_line(const Cam *c, double x0, double y0, double z0, double x1, double y1, double z1, double width, Color col) {
    double ax, ay, bx, by;
    place(c, x0, y0, z0, &ax, &ay, NULL); place(c, x1, y1, z1, &bx, &by, NULL);
    draw_line(ax, ay, bx, by, width, col);
}
static void frame_draw(const Viewer *v, const Cam *c) {
    double a = c->open * 0.75, x[4] = { c->x0, c->x1, c->x1, c->x0 }, y[4] = { c->y0, c->y0, c->y1, c->y1 }, near_d = -1e9;
    int front = 0;
    for (int i = 0; i < 4; i++) {
        double d = (x[i] - c->tx) * c->s + (y[i] - c->ty) * c->c;
        if (d > near_d) { near_d = d; front = i; }
    }
    for (int i = 0; i < 4; i++) {
        int k = (i + 1) % 4;
        Color line = 0xff8fa3bd;
        edge_line(c, x[i], y[i], 0, x[k], y[k], 0, MAX(ui_scale, 1), color_alpha(line, a * 0.75));
        edge_line(c, x[i], y[i], c->top, x[k], y[k], c->top, MAX(ui_scale, 1), color_alpha(line, a * 0.28));
        edge_line(c, x[i], y[i], 0, x[i], y[i], c->top, MAX(ui_scale, 1), color_alpha(line, a * (i == front ? 0.6 : 0.28)));
    }
    /* which end is which: the first and the last plane, at the corner to the left */
    double lx = 1e9, bx = 0, by = 0, ax = 0, ay = 0;
    for (int i = 0; i < 4; i++) {
        double px, py, qx, qy;
        place(c, x[i], y[i], 0, &px, &py, NULL); place(c, x[i], y[i], c->top, &qx, &qy, NULL);
        if (px < lx) { lx = px; bx = px; by = py; ax = qx; ay = qy; }
    }
    if (by - ay > 46 * ui_scale) {
        char t[32];
        snprintf(t, sizeof t, "plane %d", v->nz - 1);
        int w0 = text_width("plane 0", FONT_SMALL | FONT_BOLD), w1 = text_width(t, FONT_SMALL | FONT_BOLD), h = line_height(FONT_SMALL);
        viewer_text((int)MAX(bx - w0 - S(6), v->canvas.x + S(4)), (int)by - h / 2, "plane 0", color_alpha(T.text_dim, a));
        viewer_text((int)MAX(ax - w1 - S(6), v->canvas.x + S(4)), (int)ay - h / 2, t, color_alpha(T.text_dim, a));
    }
}
static bool inside(const Cam *c, double x, double y) { return x >= c->x0 && x <= c->x1 && y >= c->y0 && y <= c->y1; }
static void corners(const Cam *c, double x0, double y0, double x1, double y1, double z, double width, Color e) {
    double len = MIN(x1 - x0, y1 - y0) * 0.24;
    for (int q = 0; q < 4; q++) {
        double x = q & 1 ? x1 : x0, y = q & 2 ? y1 : y0;
        edge_line(c, x, y, z, x + (q & 1 ? -len : len), y, z, width, e);
        edge_line(c, x, y, z, x, y + (q & 2 ? -len : len), z, width, e);
    }
}
/* links, boxes and phases have no depth: the lines lie on the floor, with the picture of the cells, the letters stand on the walls */
static bool no_boxes;                                       /* a figure goes without the boxes around cells to check */
static const char *flat_marks(Viewer *v, const Cam *c, bool hover) {
    const char *tip = NULL;
    double thin = MAX(1.5 * ui_scale, 1), z = 0;
    int mx = ui_mouse_x(), my = ui_mouse_y();
    for (int i = 0; i < v->layers.n; i++) {
        Layer *l = v->layers.v[i];
        if (!l->visible || l->opacity <= 0 || (no_boxes && l->kind == LAYER_POINTS && l->symbol == SYM_SQUARE)) continue;
        if (l->kind == LAYER_SHAPES) for (int k = 0; k < l->shapes.n; k++) {
            const VShape *s = &l->shapes.v[k];
            double x0 = s->x0 + 0.5, y0 = s->y0 + 0.5, x1 = s->x1 + 0.5, y1 = s->y1 + 0.5, width = MIN(MAX(s->width * v->zoom * 0.6, thin), 4 * ui_scale);
            Color e = color_alpha(s->edge, l->opacity);
            if (str_eq(l->name, "bud \xe2\x86\x92 mother links")) { e = color_alpha(0xffffb3ab, l->opacity); width = 1.4 * ui_scale; }      /* as fine as in the flat image */
            if (!inside(c, x0, y0) || !inside(c, x1, y1)) continue;
            if (s->kind == SHAPE_LINE) edge_line(c, x0, y0, z, x1, y1, z, width, e);
            else if (s->kind == SHAPE_BOX) corners(c, x0, y0, x1, y1, z, thin, e);
            else for (int q = 0; q < 32; q++) {
                double a = q * PI / 16, b = (q + 1) * PI / 16, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, rx = (x1 - x0) / 2, ry = (y1 - y0) / 2;
                edge_line(c, cx + rx * cos(a), cy + ry * sin(a), z, cx + rx * cos(b), cy + ry * sin(b), z, width, (e >> 24) ? e : color_alpha(s->face, l->opacity));
            }
        } else if (l->kind == LAYER_POINTS && !l->has_z) for (int k = 0; k < l->points.n; k++) {
            const VPoint *p = &l->points.v[k];
            double x = p->x + 0.5, y = p->y + 0.5, h = p->size / 2, sx, sy;
            if (!inside(c, x, y)) continue;
            Color e = color_alpha(p->color, l->opacity);
            place(c, x, y, l->symbol == SYM_TEXT ? c->top : 0, &sx, &sy, NULL);
            bool under = false;
            if (l->symbol == SYM_SQUARE) {
                if (!cells_mark_3d(v, p->cell, p->other, p->color, l->opacity, place_level)) corners(c, x - h, y - h, x + h, y + h, z, 1.8 * ui_scale, e);
                under = hypot(mx - sx, my - sy) < h * v->zoom * 0.5;
            } else if (l->symbol == SYM_TEXT && p->text) {
                Rect b = viewer_phase(sx, sy, p->text, l->opacity);
                under = mx >= b.x - 2 && mx < b.x + b.w + 2 && my >= b.y - 2 && my < b.y + b.h + 2;
            } else draw_ring(sx, sy, MAX(h * v->zoom, 4 * ui_scale), thin, e);
            if (hover && under && p->tip) tip = p->tip;
        }
    }
    return tip;
}
static void hint(Rect r) {
    double t = now() - V.hint_since;
    if (V.hint_since <= 0 || t > 6) return;
    double a = MIN(ui_smooth(CLAMP((t - 0.8) / 0.3, 0, 1)), CLAMP((6 - t) / 0.5, 0, 1));
    static const char text[] = "drag: turn     wheel: zoom     right button: move     3: back to the flat image";
    int w = MIN(text_width(text, FONT_NORMAL) + S(32), r.w - S(24));
    Rect p = rect(r.x + (r.w - w) / 2, r.y + S(14), w, S(30));
    draw_round(p, S(15), color_alpha(0xe0181b21, a));
    draw_text_in(rect(p.x + S(16), p.y, p.w - S(32), p.h), text, FONT_NORMAL, color_alpha(T.text, a), ALIGN_CENTER);
    if (t < 1.1 || t > 5.5) ui_ticking(); else ui_wake_in(5.5 - t);
}

/* ================================================================================== the canvas */
static bool could(const Viewer *v) { return v->w > 0 && (v->nz > 1 || v->projections); }
void view3d_leave(Viewer *v, bool at_once) {
    if (!v->three) return;
    if (at_once || !V.in || !ui_motion) {
        if (V.in && V.room != 1) {                         /* back to the zoom of the flat image */
            double x = v->ox + v->canvas.w / 2.0 / v->zoom, y = v->oy + v->canvas.h / 2.0 / v->zoom;
            v->zoom /= V.room;
            v->ox = x - v->canvas.w / 2.0 / v->zoom; v->oy = y - v->canvas.h / 2.0 / v->zoom;
        }
        v->three = V.in = V.leaving = V.swing = false; V.room = 1; V.since = 0; V.left_at = now();
        if (v->tool == TOOL_PAN) v->tool = V.tool;
        ui_refresh();
        return;
    }
    V.yaw += swing_now(); V.swing = false;
    V.leaving = true;
    turn_to(0, 0, 1, 0.55);
    ui_refresh();
}
void view3d_toggle(Viewer *v) {
    if (v->three && !V.leaving) { view3d_leave(v, false); return; }
    if (V.leaving) { V.leaving = false; show_from(v, -0.5, 0.95, 0.6); return; }
    if (!could(v)) return;
    v->three = true;
    V.tool = v->tool; v->tool = TOOL_PAN;                  /* the brush is taken up again afterwards */
    ui_refresh();
}
void view3d_beside_step(bool running) {
    if (running && !V.busy) for (int i = 0; i < VOLUMES; i++) if (V.vol[i].fine_room > 0) {
        gl3d_volume_free(2 * i + 1);
        V.vol[i].fine_room = V.vol[i].fine_done = 0;
    }
    V.busy = running;
    if (!A.viewer->three && V.pictures) {                  /* kept for a while: who goes back and forth does not wait */
        double left = 90 - (now() - V.left_at);
        if (running || left <= 0 || V.as != A.viewer->emptied) forget(); else ui_wake_in(left);
    }
}
static void mouse(Viewer *v, Rect r, Id id, bool hover) {
    int mx = ui_mouse_x(), my = ui_mouse_y();
    double t = ui_time();
    Touch touch = ui_touch(id, r);
    if (hover && ui_wheel() != 0) {
        double f = pow(1.25, ui_wheel());
        if (ui_motion) {
            v->want_zoom = CLAMP((v->want_zoom > 0 ? v->want_zoom : v->zoom) * f, 0.02, 64);
            v->zoom_mx = mx; v->zoom_my = my;
            if (!v->zoom_t) v->zoom_t = t - 1 / 60.0;
        } else view3d_zoom_at(v, f, mx, my);
        ui_use_wheel();
        ui_refresh();
    }
    bool other = hover && !ui_is_active(id) && (ui_mouse_pressed(1) || ui_mouse_pressed(2));
    if (V.leaving) return;
    if (other || touch.pressed) {
        V.panning = other || (ui_mods() & MOD_SHIFT); V.dragging = !V.panning; V.moved = false;
        V.drag_x = V.press_x = mx; V.drag_y = V.press_y = my; V.drag_t = t;
        V.spin_yaw = V.spin_tilt = 0;
        if (V.dragging && V.swing) { V.yaw += swing_now(); V.swing = false; }
        v->go_since = 0;
        if (other) ui_set_active(id);
    }
    if (!V.dragging && !V.panning) return;
    double dx = mx - V.drag_x, dy = my - V.drag_y, dt = t - V.drag_t;
    if (hypot(mx - V.press_x, my - V.press_y) > 3 * ui_scale) V.moved = true;
    if (!ui_mouse_down(0) && !ui_mouse_down(1) && !ui_mouse_down(2)) {
        if (V.dragging && t - V.drag_t > 0.08) V.spin_yaw = V.spin_tilt = 0;      /* held still before letting go */
        V.dragging = V.panning = false;
        ui_refresh();
        return;
    }
    if (!V.moved) return;
    if (V.dragging && (dx != 0 || dy != 0)) {
        V.since = 0;
        double k = PI / MAX(MIN(r.w, r.h), 200), was = V.tilt;
        V.yaw -= dx * k; V.tilt = CLAMP(V.tilt - dy * k * 0.8, 0, PI / 2);
        if (dt > 0.001) { V.spin_yaw = 0.5 * V.spin_yaw - 0.5 * dx * k / dt; V.spin_tilt = 0.5 * V.spin_tilt + 0.5 * (V.tilt - was) / dt; }
        V.spin_yaw = CLAMP(V.spin_yaw, -5, 5); V.spin_tilt = CLAMP(V.spin_tilt, -4, 4);
        V.drag_t = t;
    } else if (V.panning) {
        double gx, gy;
        on_ground(&cam, dx / v->zoom, dy / v->zoom, &gx, &gy);
        look_at(v, v->ox + v->canvas.w / 2.0 / v->zoom - gx, v->oy + v->canvas.h / 2.0 / v->zoom - gy);
    }
    V.drag_x = mx; V.drag_y = my;
}
static i32 cell_under(Viewer *v, const Cam *c, int *px, int *py) {      /* the first cell on the way from the eye; its pixel */
    const Layer *cells = viewer_find(v, "DIC masks");
    Ray r = ray_at(c, ui_mouse_x(), ui_mouse_y());
    double from, to;
    *px = *py = -1;
    if (!cells || cells->kind != LAYER_LABELS || !cells->visible || !ray_box(c, &r, &from, &to)) return 0;
    double step = 0.7;
    for (double t = to; t > from; t -= step) {
        int x = (int)floor(r.o[0] + t * r.d[0]), y = (int)floor(r.o[1] + t * r.d[1]);
        i32 label = viewer_label_at(cells, 0, y, x);
        if (label) { *px = x; *py = y; return label; }
    }
    return 0;
}

bool view3d_canvas(Viewer *v, Rect r) {
    if (!v->three) { V.in = false; return false; }
    if (!could(v)) { v->three = v->w <= 0 && v->three; V.in = false; return false; }      /* another image is on its way: it opens in 3D */
    if (viewer_stack_missing(v)) { if (V.busy) { view3d_leave(v, true); app_toast(true, "The z-stacks can be read when the step is done"); return false; } if (!V.in) return false; }
    else if (v->nz <= 1) { view3d_leave(v, true); app_toast(true, "The shown layers have no z-stack"); return false; }
    if (v->nz <= 1) { V.in = false; return false; }
    V.frame++;
    StackLook look[SCENE_CHANNELS];
    int n = stacks_and_floor(v, look);
    bool still = !V.dragging && !V.panning && !V.since && !v->want_zoom;
    Cam before = V.in ? cam : camera(v, r, 0, 0);
    bool ready = make_ready(look, n, v, &before, V.in ? still ? 0.012 : 0.004 : 0.04, still);
    if (!V.in) {
        if (!ready) return false;                          /* the flat image stays until the stack can turn */
        V.in = true; V.leaving = V.dragging = V.panning = V.swing = false;
        V.yaw = V.tilt = 0; V.room = 1; V.height = 1;
        V.hint_since = now();
        if (!V.said) { V.said = true; if (gl3d_start()) log_line("3D view: drawn by %s", gl3d_name()); else log_line("3D view: drawn by the processor (%s)", gl3d_name()); }
        show_from(v, -0.5, 0.95, 1.0);
        cam = camera(v, r, 0, 0);
        if (gl3d_start()) {                                /* the driver translates the program at its first use: before anything moves */
            Scene first = scene_of(v, &cam, r.w, r.h, look, n);
            u32 *px = NEW_RAW(u32, r.w * r.h);
            gl3d_draw(&first, 0.1, px);
            mem_free(px);
            V.since = ui_time() + 0.02; V.cost = 0;
            ui_moving();
            return false;
        }
    }
    stage_end();                                           /* what a detection shows is made for the flat image */
    Id id = ui_id("viewer canvas");
    bool hover = ui_hovered(r), was_down = V.dragging || V.panning;
    mouse(v, r, id, hover);
    turn_by_itself(v);
    if (V.leaving && !V.since) { view3d_leave(v, true); return false; }
    cam = camera(v, r, V.yaw + swing_now(), V.tilt);

    clip_push(r);
    Scene s = scene_of(v, &cam, r.w, r.h, look, n);
    if (V.px_cap < r.w * r.h) { mem_free(V.px); V.px_cap = r.w * r.h; V.px = NEW_RAW(u32, V.px_cap); V.shown.w = 0; }
    /* as sharp as the time allows while it moves, and sharp as soon as it stands still */
    bool same = !memcmp(&s, &V.shown, sizeof s) && V.shown_as == V.shown_key, card = gl3d_start();
    static double moved_at;
    static int sharp;                                      /* without a card: the rows that are sharp already */
    double most = same ? 0.12 : card ? 0.011 : 0.045, scale = V.cost > most ? MAX(sqrt(most / V.cost), card ? 0.35 : 0.2) : 1;
    if (!V.cost && !card) scale = 0.25;
    if (!same || (card && scale > V.shown_scale + 0.05 && now() - moved_at > 0.1)) {
        double t = now();
        if (!same) moved_at = t;
        scene_draw(&s, scale, V.px);
        double cost = (now() - t) / (scale * scale);
        V.cost = V.cost ? 0.7 * V.cost + 0.3 * cost : cost;
        V.shown = s; V.shown_scale = scale; V.shown_as = V.shown_key;
        sharp = 0;
        if (scale < 1) ui_wake_in(0.11);
    } else if (V.shown_scale < 1 && now() - moved_at <= 0.1) ui_wake_in(0.03);
    else if (V.shown_scale < 1 && !card) {                 /* from the top down, a piece in every picture, so that the window never waits */
        int rows = CLAMP((int)(r.h * 0.04 / V.cost), 8, r.h);
        cpu_draw(&s, 1, V.px, sharp, MIN(sharp + rows, r.h));
        sharp += rows;
        if (sharp >= r.h) V.shown_scale = 1; else ui_moving();
    }
    int pw;
    u32 *px = ui_pixels(&pw);
    Rect cl = clip_now();
    for (int y = cl.y; y < cl.y + cl.h; y++) memcpy(px + (size_t)y * (size_t)pw + cl.x, V.px + (size_t)(y - r.y) * (size_t)r.w + (cl.x - r.x), sizeof(u32) * (size_t)cl.w);

    bool free_hand = hover && !V.dragging && !V.panning && !V.since;
    frame_draw(v, &cam);
    int hit = balls_draw(v, &cam, r, free_hand);
    const char *tip = flat_marks(v, &cam, free_hand);
    static char spot[300];
    int px0, py0;
    i32 cell = free_hand ? cell_under(v, &cam, &px0, &py0) : 0;
    if (hit >= 0) {                                        /* a line down to the floor shows over what the spot lies */
        const Ball *b = &balls.v[hit];
        const VPoint *p = &b->l->points.v[b->k];
        const Layer *cells = viewer_find(v, "DIC masks");
        i32 in = cells && cells->kind == LAYER_LABELS ? viewer_label_at(cells, 0, (int)p->y, (int)p->x) : 0;
        double gx, gy;
        place(&cam, p->x + 0.5, p->y + 0.5, 0, &gx, &gy, NULL);
        draw_line(b->x, b->y, gx, gy, MAX(1.2 * ui_scale, 1), 0xd0ffffff);
        draw_ellipse(gx, gy, 5 * ui_scale, MAX(5 * ui_scale * cam.ct, 1.5), MAX(1.2 * ui_scale, 1), 0xd0ffffff, 0);
        draw_ring(b->x, b->y, b->r + 2.5 * ui_scale, MAX(1.5 * ui_scale, 1), 0xffffffff);
        int k = snprintf(spot, sizeof spot, "%s\nplane %.0f of 0 to %d", b->l->name, p->z, v->nz - 1);
        if (v->voxel_z > 0) k += snprintf(spot + k, sizeof spot - (size_t)k, ", %.1f \xc2\xb5m above the first", p->z * v->voxel_z / 1000);
        if (cells) { if (in) snprintf(spot + k, sizeof spot - (size_t)k, "\nwithin the outline of cell %d", in); else snprintf(spot + k, sizeof spot - (size_t)k, "\noutside the cells"); }
        tip = spot;
        cell = 0;
    }
    if (was_down && !V.dragging && !V.panning && !V.moved && hover) { int x, y; cells_choose(v, cell_under(v, &cam, &x, &y), false); }
    cells_canvas_3d(v, r, free_hand && cell, !tip, py0, px0, place_level);
    char height[40] = "";
    if (V.height > 1.01) snprintf(height, sizeof height, "   height \xc3\x97%.1f", V.height);
    figure_scale_bar(v, r, height);
    hint(r);
    clip_pop();
    if (hover) ui_cursor(V.panning || V.dragging ? CUR_MOVE : CUR_ARROW);
    if (tip && hover) ui_tooltip_now(tip);
    snprintf(v->status, sizeof v->status, "drag: turn   wheel: zoom   right button: move   3: flat image to correct in");
    return true;
}

/* the same view once more, k times as large, in px: for a figure */
void view3d_draw_large(Viewer *v, u32 *px, int k) {
    Rect was = v->canvas, r = rect(0, 0, was.w * k, was.h * k);
    Cam seen = cam;
    double zoom = v->zoom, scale = ui_scale;
    v->zoom *= k; ui_scale *= k; v->canvas = r;
    StackLook look[SCENE_CHANNELS];
    int n = stacks_and_floor(v, look);
    cam = camera(v, r, V.yaw + swing_now(), V.tilt);
    Scene s = scene_of(v, &cam, r.w, r.h, look, n);
    scene_draw(&s, 1, px);
    draw_target(px, r.w, r.h);
    frame_draw(v, &cam);
    balls_draw(v, &cam, r, false);
    no_boxes = true;
    flat_marks(v, &cam, false);
    no_boxes = false;
    cam = seen;
    v->zoom = zoom; ui_scale = scale; v->canvas = was;
}
/* ================================================================================== the controls */
bool view3d_open(void) { return V.in && !V.since; }
void view3d_swing(bool on) {
    if (!V.in || on == V.swing) return;
    if (on) V.swing_since = ui_time(); else V.yaw += swing_now();
    V.swing = on;
    ui_refresh();
}
void view3d_report(Buf *b) {
    if (gl3d_start()) buf_fmt(b, "3D view drawn by %s, %.1f ms for a picture at full resolution", gl3d_name(), V.cost * 1000);
    else buf_fmt(b, "3D view drawn by the processor (%s), %.0f ms for a picture at full resolution", gl3d_name(), V.cost * 1000);
    buf_fmt(b, "; at last %.0f %% of the resolution while it turned\n", V.shown_scale * 100);
}
void view3d_button(Viewer *v, Rect r) {
    bool on = v->three && !V.leaving;
    if (ui_button(r, "3D", (on ? UI_ON : 0) | (could(v) ? 0 : UI_DISABLED))) view3d_toggle(v);
    ui_tooltip(r, could(v) ? "Turn the stack around and look at it from the side (key 3). For looking: correcting is done in the flat image.\n"
                             "The walls are the outlines of the cells, straight up: what lies within them is counted for the cell."
                           : "Open an image with a z-stack first");
}
void view3d_controls(Viewer *v, Rect r) {
    int off = V.in && !V.leaving ? 0 : UI_DISABLED;
    if (ui_button(cut_left(&r, S(66)), "above", off)) show_from(v, 0, 0, 0.6);
    ui_tooltip(rect(r.x - S(66), r.y, S(66), r.h), "Straight from above, as the maximum projection");
    cut_left(&r, S(4));
    if (ui_button(cut_left(&r, S(54)), "tilted", off)) show_from(v, -0.5, 0.95, 0.6);
    cut_left(&r, S(4));
    if (ui_button(cut_left(&r, S(50)), "side", off)) show_from(v, 0, PI / 2, 0.6);
    ui_tooltip(rect(r.x - S(50), r.y, S(50), r.h), "From the side: how high every spot lies");
    cut_left(&r, S(12));
    Rect box = cut_left(&r, S(74));
    bool swing = V.swing;
    if (ui_check(box, "swing", &swing, off)) view3d_swing(swing);
    ui_tooltip(box, "The stack swings gently by itself, which shows what lies in front");
    cut_left(&r, S(8));
    char t[32];
    snprintf(t, sizeof t, "height \xc3\x97%.1f", V.height);
    ui_label(cut_left(&r, S(78)), t, T.text_dim);
    if (r.w > S(50)) {
        Rect sl = rect(r.x, r.y, MIN(r.w - S(8), S(180)), r.h);
        double h = V.height;
        if (ui_slider(sl, "height of the stack", &h, 1, 5, off)) { V.height = h < 1.08 ? 1 : h; ui_refresh(); }
        ui_tooltip(sl, "\xc3\x97" "1: the true proportions (from the voxel size of the config). Higher pulls the planes apart");
    }
}
void view3d_keys(Viewer *v) {
    if (!V.in || V.leaving) return;
    static const int keys[4] = { KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN };
    static const double by[4][2] = { { 0.26, 0 }, { -0.26, 0 }, { 0, 0.2 }, { 0, -0.2 } };
    for (int i = 0; i < 4; i++) if (ui_key(keys[i], 0)) {
        double yaw = (V.since ? V.to[0] : V.yaw) + by[i][0], tilt = CLAMP((V.since ? V.to[1] : V.tilt) + by[i][1], 0, PI / 2);
        turn_to(yaw, tilt, V.room, 0.25);
    }
    (void)v;
}
