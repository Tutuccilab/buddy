#include <stdlib.h>
#include "vsi.h"

typedef struct { int c[8]; i64 off; u32 bytes; } Chunk;
struct Vsi { char *path, *series; File *f; StrList names; int dims, zdim, cdim, nz, nc, w, h, tw, th; PType type; Chunk *v; int n; };

static u32 r32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 r64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }

/* The .vsi itself is a TIFF with tagged blocks behind it: type, tag, next, size, data. Two of them matter here. */
static void read_tags(Vsi *v, const char *path) {
    size_t n;
    u8 *d = file_read(path, &n);
    for (size_t i = 4; i + 16 < n; i++) {
        u32 tag = r32(d + i), type = r32(d + i - 4), size = r32(d + i + 8);
        if (tag == 2030 && type == 0x2000 && size > 2 && size < 2000 && i + 12 + size <= n && !v->series) {     /* stack name, UTF-16 */
            Buf b = {0};
            buf_add(&b, "", 0);
            for (u32 k = 0; k + 1 < size; k += 2) {
                unsigned c = d[i + 12 + k] | (unsigned)d[i + 13 + k] << 8;
                if (!c) break;
                u8 o[3] = { (u8)c, 0, 0 }; size_t m = 1;
                if (c >= 0x800) { o[0] = (u8)(0xE0 | c >> 12); o[1] = (u8)(0x80 | (c >> 6 & 63)); o[2] = (u8)(0x80 | (c & 63)); m = 3; }
                else if (c >= 0x80) { o[0] = (u8)(0xC0 | c >> 6); o[1] = (u8)(0x80 | (c & 63)); m = 2; }
                buf_add(&b, o, m);
            }
            if (*b.v && !str_eq(b.v, "macro image") && !str_eq(b.v, "Overview") && !str_eq(b.v, "Label")) v->series = b.v;
        }
        if (tag == 2053 && (type & 0xffff) == 0x103 && size == 16) {                                            /* image size */
            int w = (int)r32(d + i + 20), h = (int)r32(d + i + 24);
            if (w >= v->w && h >= v->h && w < 200000 && h < 200000) { v->w = w; v->h = h; }
        }
    }
    mem_free(d);
}

Vsi *vsi_open(const char *path) {
    Vsi *v = NEW(Vsi, 1);
    v->path = str_dup(path);
    char *dir = path_dir(path), *stem = path_stem(path);
    char *data = str_fmt("%s/_%s_", dir, stem);
    if (!dir_exists(data)) fail("%s: the folder _%s_ with the pixel data is missing", path, stem);
    char *ets = str_fmt("%s/stack1/frame_t_0.ets", data);
    if (!file_exists(ets)) {
        ets = NULL;
        i64 most = 0;
        StrList s = dir_list(data);
        for (int i = 0; i < s.n; i++) {
            char *p = str_fmt("%s/%s/frame_t_0.ets", data, s.v[i]);
            if (file_exists(p) && file_size(p) > most) { most = file_size(p); ets = p; }
        }
        if (!ets) fail("%s: no pixel data (.ets) in the folder _%s_", path, stem);
    }
    v->f = f_open(ets, "r");
    i64 size = f_size(v->f);
    u8 h[64], e[40];
    f_read(v->f, 0, h, 64);
    if (memcmp(h, "SIS", 4)) fail("%s: not an Olympus pixel file", ets);
    v->dims = (int)r32(h + 12);
    i64 eoff = (i64)r64(h + 16), coff = (i64)r64(h + 32);
    v->n = (int)r32(h + 40);
    if (v->dims < 3 || v->dims > 8 || v->n < 1 || v->n > 10000000) fail("%s: unexpected layout", ets);
    f_read(v->f, eoff, e, 40);
    if (memcmp(e, "ETS", 4)) fail("%s: unexpected layout", ets);
    int ptype = (int)r32(e + 8), per = (int)r32(e + 12), comp = (int)r32(e + 20);
    v->tw = (int)r32(e + 28); v->th = (int)r32(e + 32);
    static const int T[] = { -1, I8, U8, I16, U16, I32, U32, -1, -1, F32, F64 };
    if (ptype < 1 || ptype > 10 || T[ptype] < 0 || per != 1) fail("%s: this pixel type is not supported (one grey channel per fluorophore is expected)", path);
    if (comp != 0) fail("%s: the pixels are compressed (type %d). Export the image as a multi-page TIFF from cellSens or Fiji, which buddy can read", path, comp);
    v->type = (PType)T[ptype];
    size_t rec = 20 + 4 * (size_t)v->dims;
    if (coff + (i64)(rec * (size_t)v->n) > size) fail("%s is cut short: copy it again from the microscope", ets);
    u8 *c = mem_raw(rec * (size_t)v->n);
    f_read(v->f, coff, c, rec * (size_t)v->n);
    v->v = NEW(Chunk, v->n);
    int top[8] = {0}, keep = 0;
    for (int i = 0; i < v->n; i++) {
        u8 *p = c + (size_t)i * rec;
        Chunk k = {0};
        for (int d = 0; d < v->dims; d++) k.c[d] = (int)r32(p + 4 + 4 * d);
        k.off = (i64)r64(p + 4 + 4 * v->dims); k.bytes = r32(p + 12 + 4 * v->dims);
        if (v->dims > 3 && k.c[v->dims - 1] != 0) continue;            /* smaller copies of the image */
        for (int d = 0; d < v->dims; d++) top[d] = MAX(top[d], k.c[d]);
        v->v[keep++] = k;
    }
    v->n = keep;
    mem_free(c);
    int gw = (top[0] + 1) * v->tw, gh = (top[1] + 1) * v->th;
    read_tags(v, path);
    if (v->w <= gw - v->tw || v->w > gw || v->h <= gh - v->th || v->h > gh) { v->w = gw; v->h = gh; }
    if (!v->series) {                                                   /* no stack name: the filters are in the file name */
        const char *p = strstr(stem, "_CY");
        v->series = str_dup(p ? p + 1 : stem);
    }
    const char *s = str_starts(v->series, "001 ") ? v->series + 4 : v->series;
    while (*s) {
        size_t k = strcspn(s, ",");
        char *t = str_dupn(s, k);
        PUSH(v->names, str_trim(t));
        s += k + (s[k] == ',');
    }
    /* which coordinate counts channels and which z: the one with as many steps as there are filter names */
    v->zdim = 2; v->cdim = 3;
    if (v->dims <= 4) v->cdim = -1;
    int last = v->dims - 1;
    for (int d = 2; d < last; d++) if (top[d] + 1 == v->names.n && v->names.n > 1) v->cdim = d;
    if (v->cdim == 2) v->zdim = 3;
    for (int d = 2; d < last; d++) if (d != v->cdim && top[d] > top[v->zdim]) v->zdim = d;
    v->nz = v->zdim < last ? top[v->zdim] + 1 : 1;
    v->nc = v->cdim > 0 ? top[v->cdim] + 1 : 1;
    return v;
}
void vsi_close(Vsi *v) { if (v && v->f) { f_close(v->f); v->f = NULL; } }
const char *vsi_series(const Vsi *v) { return v->series; }
StrList vsi_channels(const Vsi *v) { return v->names; }

typedef struct { Vsi *v; Arr out; int channel; } Job;
static void read_tile(void *c, int i) {
    Job *j = c;
    Vsi *v = j->v;
    Chunk *k = &v->v[i];
    if ((v->cdim > 0 ? k->c[v->cdim] : 0) != j->channel) return;
    for (int d = 2; d < v->dims - 1; d++) if (d != v->cdim && d != v->zdim && k->c[d]) return;      /* first time point */
    int z = v->nz > 1 ? k->c[v->zdim] : 0, x0 = k->c[0] * v->tw, y0 = k->c[1] * v->th;
    size_t bs = (size_t)type_size(v->type), need = (size_t)v->tw * (size_t)v->th * bs;
    if (k->bytes < need) fail("%s: damaged pixel data", v->path);
    u8 *out = arr_plane(j->out, z);
    if (v->tw == v->w && v->th == v->h) { f_read(v->f, k->off, out, need); return; }
    u8 *t = mem_raw(need);
    f_read(v->f, k->off, t, need);
    for (int y = 0; y < v->th && y0 + y < v->h; y++) if (x0 < v->w)
        memcpy(out + ((size_t)(y0 + y) * (size_t)v->w + (size_t)x0) * bs, t + (size_t)y * (size_t)v->tw * bs, (size_t)MIN(v->tw, v->w - x0) * bs);
    mem_free(t);
}
Arr vsi_read(Vsi *v, int channel) {
    if (channel < 0 || channel >= v->nc) fail("%s has %d channels, no channel %d", v->path, v->nc, channel + 1);
    Job j = { v, arr_new(v->type, v->nz, v->h, v->w), channel };
    parallel_for(v->n, read_tile, &j);
    return j.out;
}
