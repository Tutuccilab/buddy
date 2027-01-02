/* check_reading.c - runs step 1 (reading.c) from the command line; compare_reading.py compares the result with Python.
   gcc -std=gnu11 -O2 -Wall -Wextra -o check_reading desktop/tests/check_reading.c desktop/src/reading.c desktop/src/base.c
       desktop/src/image.c desktop/src/deflate.c desktop/src/json.c desktop/src/vsi.c desktop/src/imgproc.c -lm -lpthread

   check_reading step <image file> <DIC file or -> <image folder> <config.json>    step 1; prints the result as JSON
        config.json: {"channels": {...}, "parameters": {"dic_channel": .., "tiff_axes": ..}}
   check_reading info <tiff>                         axes, shape and channel names (is_stack)
   check_reading vsi <file.vsi>                      md5 of every channel as vsi_read gives it
   check_reading md5 <tiff>                          size, type and md5 of the pixels as tiff_read gives them
   check_reading projection <image folder> <channel> <out.tif>      channel_projection, saved
   check_reading save_projection <stack.tif> <as stack file>        save_projection(as, the stack)
   check_reading plain <in.tif> <out.tif> [2d]       tiff_save_plain of the planes of in.tif
   check_reading ome <in.tif> <out.tif> <channel>    tiff_save_ome */
#include <stdio.h>
#include <stdlib.h>
#include "../src/reading.h"
#include "../src/vsi.h"
#include "../src/deflate.h"

static const char *const TYPES[] = { "uint8", "int8", "uint16", "int16", "uint32", "int32", "float32", "float64", "int64" };
static Json *strs(StrList l) { Json *j = json_list(); for (int i = 0; i < l.n; i++) json_push(j, json_str(l.v[i])); return j; }
static void quiet(const char *line) { (void)line; }

static int run(int c, char **v) {
    const char *what = c > 1 ? v[1] : "";
    if (c > 5 && !strcmp(what, "step")) {
        Json *cfg = json_load(v[5]);
        ReadResult r = read_step(v[2], !strcmp(v[3], "-") ? NULL : v[3], v[4], json_get(cfg, "channels"), json_get(cfg, "parameters"));
        Json *out = json_dict(), *shape = json_list(), *dic = json_list();
        json_set(out, "channels", strs(r.channels));
        json_set(out, "sources", strs(r.sources));
        json_set(out, "dtype", json_str(TYPES[r.type]));
        json_push(shape, json_int(r.planes)); json_push(shape, json_int(r.height)); json_push(shape, json_int(r.width));
        json_set(out, "shape", shape);
        json_set(out, "dic_dtype", json_str(TYPES[r.dic_type]));
        json_push(dic, json_int(r.dic_planes)); json_push(dic, json_int(r.dic_height)); json_push(dic, json_int(r.dic_width));
        json_set(out, "dic_shape", dic);
        json_set(out, "dic_from_stack", json_bool(r.dic_from_stack));
        json_set(out, "seconds", json_float(r.seconds));
        json_set(out, "results", read_results(&r, json_get(cfg, "channels")));
        printf("%s\n", json_dump(out, 1, false));
        read_result_free(&r);
    } else if (c > 2 && !strcmp(what, "info")) {
        StackInfo s;
        if (!stack_info(v[2], &s)) { printf("null\n"); return 0; }
        Json *out = json_dict(), *shape = json_list();
        for (int i = 0; i < s.dims; i++) json_push(shape, json_int(s.shape[i]));
        json_set(out, "axes", json_str(s.axes));
        json_set(out, "shape", shape);
        json_set(out, "channel_names", strs(s.channel_names));
        json_set(out, "ome", json_bool(s.ome));
        json_set(out, "imagej", json_bool(s.imagej));
        printf("%s\n", json_dump(out, 1, false));
    } else if (c > 2 && !strcmp(what, "vsi")) {
        Vsi *s = vsi_open(v[2]);
        printf("series %s\n", vsi_series(s));
        for (int i = 0; i < vsi_channels(s).n; i++) {
            double t = now();
            Arr a = vsi_read(s, i);
            char h[33];
            md5_hex(a.p, arr_count(a) * (size_t)type_size(a.type), h);
            printf("%s %d %d %d %s %s %.2fs\n", vsi_channels(s).v[i], a.d, a.h, a.w, TYPES[a.type], h, now() - t);
            arr_free(&a);
        }
    } else if (c > 2 && !strcmp(what, "md5")) {
        Arr a = tiff_read(v[2]);
        char h[33];
        md5_hex(a.p, arr_count(a) * (size_t)type_size(a.type), h);
        printf("%d %d %d %s %s\n", a.d, a.h, a.w, TYPES[a.type], h);
    } else if (c > 4 && !strcmp(what, "projection")) {
        double t = now();
        Arr m = channel_projection(v[2], v[3]);
        fprintf(stderr, "channel_projection %.2fs\n", now() - t);
        tiff_save_plain(v[4], m, false);
    } else if (c > 3 && !strcmp(what, "save_projection")) {
        save_projection(v[3], tiff_read(v[2]));
    } else if (c > 3 && !strcmp(what, "plain")) {
        Arr a = tiff_read(v[2]);
        tiff_save_plain(v[3], a, c <= 4);
    } else if (c > 4 && !strcmp(what, "ome")) {
        Arr a = tiff_read(v[2]);
        double t = now();
        tiff_save_ome(v[3], a, v[4]);
        fprintf(stderr, "tiff_save_ome %.2fs\n", now() - t);
    } else { fprintf(stderr, "usage: see the top of check_reading.c\n"); return 2; }
    return 0;
}
int main(int c, char **v) {
    if (getenv("CHECK_QUIET")) log_hook = quiet;
    Guard g;
    volatile int code = 1;
    if (TRY(&g)) { code = run(c, v); guard_ok(&g); }
    else printf("ERROR: %s\n", g.message);
    return code;
}
