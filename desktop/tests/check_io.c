#include <stdio.h>
#include "../src/vsi.h"
#include "../src/deflate.h"
#include "../src/json.h"
int main(int c, char **v) {
    if (c > 2 && !strcmp(v[1], "vsi")) { Vsi *s = vsi_open(v[2]); printf("%s\n", vsi_series(s));
        for (int i = 0; i < vsi_channels(s).n; i++) { double t = now(); Arr a = vsi_read(s, i); char h[33]; double t1 = now(); md5_hex(a.p, arr_count(a) * 2, h); printf("%s %dx%dx%d %s %.2fs\n", vsi_channels(s).v[i], a.d, a.h, a.w, h, t1 - t);
            if (c > 3 && !i) { t = now(); tiff_write(v[3], a, "ASH1CLB2"); printf("write %.2fs %.0f MB\n", now() - t, file_size(v[3]) / 1e6); t = now(); Arr b = tiff_read(v[3]); printf("read %.2fs same=%d\n", now() - t, !memcmp(a.p, b.p, arr_count(a) * 2)); }
            arr_free(&a); } }
    if (c > 2 && !strcmp(v[1], "tiff")) { TiffInfo i = tiff_info(v[2]); printf("axes %s planes %d ch %d", i.axes, i.planes, i.channels.n); for (int k = 0; k < i.channels.n; k++) printf(" [%s]", i.channels.v[k]); Arr a = tiff_read(v[2]); char h[33]; md5_hex(a.p, arr_count(a) * (size_t)type_size(a.type), h); printf(" %d %d %d type %d %s\n", a.d, a.h, a.w, a.type, h); if (c > 3) tiff_write(v[3], a, NULL); }
    if (c > 2 && !strcmp(v[1], "json")) printf("%s\n", c > 3 ? json_config(json_load(v[2])) : json_dump(json_load(v[2]), 4, true));
    if (c > 3 && !strcmp(v[1], "npy")) { Table t = npy_read(v[2]); printf("%d %d\n", t.n, t.cols); npy_write(v[3], t); }
}
