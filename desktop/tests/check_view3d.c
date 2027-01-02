/* check_view3d.c - the 3D view (src/view3d.c, src/gl3d.c) on a made-up stack: is the picture from above the maximum projection, do
   things lie where the voxel size puts them, do the graphics card and the processor draw the same, and how long does it take.

   gcc -std=gnu11 -O2 -Isrc tests/check_view3d.c $(ls src/*.c | grep -v -e main.c -e engine_stub.c -e nn_) build/linux/nn_*.o -lX11 -lm -lpthread -ldl -o check_view3d
   BUDDY_3D=cpu ./check_view3d a.raw; BUDDY_3D=gl ./check_view3d a.raw      the second run compares with the first
   ./check_view3d big [b.raw]                                               the time (and that comparison), for a field of 41 x 2304 x 2304 in four channels */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "../src/view3d.h"
#include "../src/gl3d.h"

enum { W = 700, H = 600 };
static int bad;
static void check(bool ok, const char *what, double got, double limit) {
    printf("%s  %-66s %.3f (limit %.3f)\n", ok ? "ok  " : "BAD ", what, got, limit);
    bad += !ok;
}
static u32 seed = 1;
static double rnd(void) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.0; }
static Arr stack(int d, int h, int w, int spots) {
    Arr a = arr_new(U16, d, h, w);
    u16 *p = a.p;
    for (size_t i = 0; i < arr_count(a); i++) p[i] = (u16)(100 + ((u32)i * 2654435761u >> 27));
    for (int s = 0; s < spots; s++) {
        int z = (int)(rnd() * d), y = 5 + (int)(rnd() * (h - 10)), x = 5 + (int)(rnd() * (w - 10));
        for (int c = -1; c <= 1; c++) for (int b = -4; b <= 4; b++) for (int e = -4; e <= 4; e++) {
            if (z + c < 0 || z + c >= d) continue;
            u16 *q = &p[((size_t)(z + c) * (size_t)h + (size_t)(y + b)) * (size_t)w + (size_t)(x + e)];
            *q = (u16)MIN(*q + 900 * exp(-(b * b + e * e) / 5.0 - c * c), 4000);
        }
    }
    return a;
}
static Viewer *made(int d, int h, int w, int channels, int spots) {
    static const char *const colour[] = { "magenta", "gold", "lime", "blue" };
    Viewer *v = viewer_new();
    Arr dic = arr_new(U16, 1, h, w);
    for (int i = 0; i < h * w; i++) ((u16 *)dic.p)[i] = (u16)(300 + 40 * sin(i % w / 9.0) + 40 * sin(i / w / 13.0));
    Layer *l = viewer_add_image(v, "DIC", dic, "gray");
    l->lo = l->auto_lo = 0; l->hi = l->auto_hi = 1000;
    for (int k = 0; k < channels; k++) {
        l = viewer_add_image(v, colour[k], stack(d, h, w, spots), colour[k]);
        l->lo = l->auto_lo = 200; l->hi = l->auto_hi = 900;
    }
    v->voxel_z = 200; v->voxel_xy = 65;
    v->canvas = rect(0, 0, W, H);
    return v;
}
static void look_at(Viewer *v, double x, double y, double zoom) { v->zoom = zoom; v->ox = x - W / 2.0 / zoom; v->oy = y - H / 2.0 / zoom; }
static double differ(const u32 *a, const u32 *b, int n, double *most) {      /* mean difference of the channels, 0..255 */
    double sum = 0;
    *most = 0;
    for (int i = 0; i < n; i++) for (int s = 0; s < 24; s += 8) { double d = abs((int)(a[i] >> s & 255) - (int)(b[i] >> s & 255)); sum += d; *most = MAX(*most, d); }
    return sum / n / 3;
}
/* the middle of what shines in part of the picture */
static void middle(const u32 *p, int y0, int y1, double *x, double *y) {
    double s = 0, sx = 0, sy = 0;
    for (int b = y0; b < y1; b++) for (int a = 0; a < W; a++) { double g = p[b * W + a] >> 8 & 255; if (g > 90) { s += g; sx += g * (a + 0.5); sy += g * (b + 0.5); } }
    *x = sx / s; *y = sy / s;
}
int main(int argc, char **argv) {
    bool big = argc > 1 && str_eq(argv[1], "big"), card = gl3d_start();
    printf("drawn by: %s%s\n", card ? "" : "the processor: ", gl3d_name());
    ui_init(1);
    u32 *out = NEW(u32, W * H), *flat = NEW(u32, W * H);
    double t, most;
    if (big) {
        Viewer *v = made(41, 2304, 2304, 4, 20000);
        look_at(v, 1152, 1152, 0.26);
        double tic = now();
        view3d_picture(v, W, H, 0, 0, out, card, &t);
        printf("getting ready %.2f s\n", now() - tic - t);
        static const struct { const char *what; double zoom, tilt; } at[] = { { "whole field, from above", 0.26, 0 }, { "whole field, tilted", 0.26, 0.95 }, { "whole field, from the side", 0.26, 1.57 }, { "some cells, tilted", 3, 0.95 } };
        for (int i = 0; i < COUNT(at); i++) {
            look_at(v, 1152, 1152, at[i].zoom);
            view3d_picture(v, W, H, 0.5, at[i].tilt, out, card, &t);
            view3d_picture(v, W, H, 0.5, at[i].tilt, out, card, &t);
            printf("%-30s %7.1f ms at %d x %d\n", at[i].what, t * 1000, W, H);
        }
        if (argc > 2 && file_exists(argv[2])) {            /* zoomed in: the channels at full size */
            size_t len;
            double d = differ(out, (u32 *)file_read(argv[2], &len), W * H, &most);
            check(d < 1.5, "some cells: mean difference with the other run", d, 1.5);
        } else if (argc > 2) file_write(argv[2], out, sizeof(u32) * W * H);
        return 0;
    }
    /* from above it is the maximum projection: one pixel of the window per pixel of the image */
    Viewer *v = made(21, H, W, 3, 1500);
    look_at(v, W / 2.0, H / 2.0, 1);
    view3d_picture(v, W, H, 0, 0, out, card, &t);
    StackLook look[SCENE_CHANNELS];
    int n = viewer_flat_picture(v, flat, look, SCENE_CHANNELS);
    for (int i = 0; i < W * H; i++) {
        double sum[3] = { flat[i] >> 16 & 255, flat[i] >> 8 & 255, flat[i] & 255 };
        for (int k = 0; k < n; k++) {
            int top = 0;
            for (int z = 0; z < 21; z++) top = MAX(top, ((u16 *)look[k].layer->data.p)[z * W * H + i]);
            double b = pow(CLAMP((top - look[k].lo) / (look[k].hi - look[k].lo), 0, 1), look[k].bend) * look[k].opacity;
            for (int s = 0; s < 3; s++) sum[s] += b * (look[k].color >> (16 - 8 * s) & 255);
        }
        flat[i] = (u32)MIN(sum[0], 255) << 16 | (u32)MIN(sum[1], 255) << 8 | (u32)MIN(sum[2], 255);
    }
    double d = differ(out, flat, W * H, &most);
    check(d < 1.0, "from above = maximum projection: mean difference of 255", d, 1.0);
    check(most <= 6, "from above = maximum projection: largest difference of 255", most, 6);

    /* two spots, 30 planes apart: from the side they are 30 x 200 / 65 pixels apart */
    Viewer *two = viewer_new();
    Arr a = arr_new(U16, 41, 300, 300);
    static const int at[2][3] = { { 5, 150, 100 }, { 35, 150, 180 } };
    for (int i = 0; i < 2; i++) for (int b = -2; b <= 2; b++) for (int c = -2; c <= 2; c++) ((u16 *)a.p)[(at[i][0] * 300 + at[i][1] + b) * 300 + at[i][2] + c] = 1000;
    Layer *l = viewer_add_image(two, "two", a, "green");
    l->lo = l->auto_lo = 0; l->hi = l->auto_hi = 1000;
    two->voxel_z = 200; two->voxel_xy = 65; two->canvas = rect(0, 0, W, H);
    look_at(two, 150, 150, 2);
    view3d_picture(two, W, H, 0, 1.5707963, out, card, &t);
    double x0, y0, x1, y1;
    middle(out, 0, H / 2, &x1, &y1); middle(out, H / 2, H, &x0, &y0);      /* the higher plane is higher up */
    check(fabs((y0 - y1) / 2 - 30 * 200 / 65.0) < 1, "from the side: height between two spots, off by (pixels)", fabs((y0 - y1) / 2 - 30 * 200 / 65.0), 1);
    check(fabs((x1 - x0) / 2 - 80) < 1, "from the side: distance between two spots, off by (pixels)", fabs((x1 - x0) / 2 - 80), 1);

    /* the same on the card and on the processor */
    look_at(v, W / 2.0, H / 2.0, 1.3);
    view3d_picture(v, W, H, 0.6, 0.95, out, card, &t);
    printf("      tilted, 3 channels of 21 x %d x %d: %.1f ms\n", H, W, t * 1000);
    if (argc > 1 && file_exists(argv[1])) {
        size_t len;
        u32 *was = (u32 *)file_read(argv[1], &len);
        d = differ(out, was, W * H, &most);
        check(d < 1.5, "tilted: mean difference with the other run", d, 1.5);
    } else if (argc > 1) file_write(argv[1], out, sizeof(u32) * W * H);
    printf(bad ? "%d checks failed\n" : "all good\n", bad);
    return bad > 0;
}
