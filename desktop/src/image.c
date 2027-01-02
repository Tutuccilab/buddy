#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "deflate.h"
#include "image.h"
#include "json.h"

int type_size(PType t) { static const int S[] = { 1, 1, 2, 2, 4, 4, 4, 8, 8 }; return S[t]; }
Arr arr_new(PType t, int d, int h, int w) {
    Arr a = { t, d, h, w, NULL };
    a.p = mem(arr_count(a) * (size_t)type_size(t));
    return a;
}
void arr_free(Arr *a) { mem_free(a->p); a->p = NULL; }
double arr_get(Arr a, size_t i) {
    switch (a.type) {
    case U8: return ((u8 *)a.p)[i];
    case I8: return ((int8_t *)a.p)[i];
    case U16: return ((u16 *)a.p)[i];
    case I16: return ((int16_t *)a.p)[i];
    case U32: return ((u32 *)a.p)[i];
    case I32: return ((i32 *)a.p)[i];
    case F32: return ((float *)a.p)[i];
    case F64: return ((double *)a.p)[i];
    case I64: return (double)((i64 *)a.p)[i];
    }
    return 0;
}
Arr arr_to(Arr a, PType t) {
    Arr b = arr_new(t, a.d, a.h, a.w);
    size_t n = arr_count(a);
    if (t == a.type) { memcpy(b.p, a.p, n * (size_t)type_size(t)); return b; }
#define TO(T, CT) case T: for (size_t i = 0; i < n; i++) ((CT *)b.p)[i] = (CT)arr_get(a, i); break;
    if (t == F32 && a.type == U16) { for (size_t i = 0; i < n; i++) ((float *)b.p)[i] = ((u16 *)a.p)[i]; return b; }
    if (t == I32 && a.type == U16) { for (size_t i = 0; i < n; i++) ((i32 *)b.p)[i] = ((u16 *)a.p)[i]; return b; }
    switch (t) { TO(U8, u8) TO(I8, int8_t) TO(U16, u16) TO(I16, int16_t) TO(U32, u32) TO(I32, i32) TO(F32, float) TO(F64, double) TO(I64, i64) }
    return b;
}
static void max_into(Arr m, const void *plane) {
    size_t n = (size_t)m.h * (size_t)m.w;
#define MX(T, CT) case T: { CT *a = m.p; const CT *b = plane; for (size_t i = 0; i < n; i++) a[i] = b[i] > a[i] ? b[i] : a[i]; break; }
    switch (m.type) { MX(U8, u8) MX(I8, int8_t) MX(U16, u16) MX(I16, int16_t) MX(U32, u32) MX(I32, i32) MX(F32, float) MX(F64, double) MX(I64, i64) }
}
Arr max_project(Arr s) {
    Arr m = arr_new(s.type, 1, s.h, s.w);
    memcpy(m.p, s.p, (size_t)s.h * (size_t)s.w * (size_t)type_size(s.type));
    for (int z = 1; z < s.d; z++) max_into(m, arr_plane(s, z));
    return m;
}

typedef struct { Arr s, m; int rows; } AllMaxJob;
static void max_rows(void *ctx, int part) {
    const AllMaxJob *j = ctx;
    int y0 = part * j->rows, n = MIN(j->rows, j->s.h - y0);
    size_t skip = (size_t)y0 * (size_t)j->s.w * (size_t)type_size(j->s.type);
    Arr band = { j->s.type, 1, n, j->s.w, (char *)j->m.p + skip };
    memcpy(band.p, (const char *)j->s.p + skip, (size_t)n * (size_t)j->s.w * (size_t)type_size(j->s.type));
    for (int z = 1; z < j->s.d; z++) max_into(band, (const char *)arr_plane(j->s, z) + skip);
}
Arr max_project_all_cores(Arr s) {
    AllMaxJob j = { s, arr_new(s.type, 1, s.h, s.w), 64 };
    parallel_for((s.h + j.rows - 1) / j.rows, max_rows, &j);
    return j.m;
}

/* ================================================================================================= TIFF, reading */
typedef struct { int w, h, bits, format, compression, predictor, samples, tw, th, photometric; u64 *off, *len; int parts; } Page;
typedef struct { const char *path; File *f; i64 size; bool be, big; Page *v; int n, cap; char *desc, *ij_labels; } Tiff;

static u64 num(const Tiff *t, const u8 *p, int k) { u64 v = 0; for (int i = 0; i < k; i++) v |= (u64)p[t->be ? k - 1 - i : i] << (8 * i); return v; }
static const int TSIZE[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8 };

static u64 *tag_values(Tiff *t, int type, u64 count, const u8 *inl, i64 *where) {
    if (type > 18 || !TSIZE[type] || count > (u64)t->size) fail("%s: damaged TIFF tag", t->path);
    size_t bytes = (size_t)count * (size_t)TSIZE[type];
    int room = t->big ? 8 : 4;
    u8 *raw = mem(bytes + 16);
    if (bytes <= (size_t)room) memcpy(raw, inl, bytes);
    else { i64 o = (i64)num(t, inl, room); if (where) *where = o; if (o + (i64)bytes > t->size) fail("%s: the TIFF file is cut short", t->path); f_read(t->f, o, raw, bytes); }
    u64 *v = NEW(u64, count + 1);
    for (u64 i = 0; i < count; i++) v[i] = num(t, raw + i * (u64)TSIZE[type], TSIZE[type]);
    mem_free(raw);
    return v;
}
static Tiff tiff_open(const char *path) {
    Tiff t = { .path = path };
    t.f = f_open(path, "r");
    t.size = f_size(t.f);
    u8 h[16];
    if (t.size < 16) { f_close(t.f); fail("%s is not a TIFF file", path); }
    f_read(t.f, 0, h, 16);
    t.be = h[0] == 'M';
    u64 magic = num(&t, h + 2, 2);
    if ((h[0] != 'I' && h[0] != 'M') || h[0] != h[1] || (magic != 42 && magic != 43)) { f_close(t.f); fail("%s is not a TIFF file", path); }
    t.big = magic == 43;
    u64 ifd = t.big ? num(&t, h + 8, 8) : num(&t, h + 4, 4);
    int es = t.big ? 20 : 12;
    while (ifd) {
        u8 b[8];
        if ((i64)ifd + 8 > t.size) break;
        f_read(t.f, (i64)ifd, b, t.big ? 8 : 2);
        u64 n = num(&t, b, t.big ? 8 : 2);
        size_t bytes = (size_t)n * (size_t)es + 8;
        i64 at = (i64)ifd + (t.big ? 8 : 2);
        if (n > 4096 || at + (i64)(n * (u64)es) + (t.big ? 8 : 4) > t.size) fail("%s: damaged TIFF directory", path);
        u8 *e = mem(bytes);
        f_read(t.f, at, e, (size_t)n * (size_t)es + (t.big ? 8u : 4u));
        Page p = { .bits = 1, .format = 1, .compression = 1, .predictor = 1, .samples = 1 };
        u64 rows = 0; u64 *bc = NULL; bool thumb = false;
        for (u64 i = 0; i < n; i++) {
            u8 *q = e + i * (u64)es;
            int tag = (int)num(&t, q, 2), type = (int)num(&t, q + 2, 2);
            u64 count = num(&t, q + 4, t.big ? 8 : 4);
            const u8 *in = q + (t.big ? 12 : 8);
            u64 *v;
            switch (tag) {
            case 254: v = tag_values(&t, type, count, in, NULL); thumb = v[0] & 1; break;
            case 256: v = tag_values(&t, type, count, in, NULL); p.w = (int)v[0]; break;
            case 257: v = tag_values(&t, type, count, in, NULL); p.h = (int)v[0]; break;
            case 258: v = tag_values(&t, type, count, in, NULL); p.bits = (int)v[0]; break;
            case 259: v = tag_values(&t, type, count, in, NULL); p.compression = (int)v[0]; break;
            case 262: v = tag_values(&t, type, count, in, NULL); p.photometric = (int)v[0]; break;
            case 270: if (!t.desc && type == 2) { v = tag_values(&t, 1, count, in, NULL); char *s = mem(count + 1); for (u64 k = 0; k < count; k++) s[k] = (char)v[k]; t.desc = s; mem_free(v); } break;
            case 273: case 324: p.off = tag_values(&t, type, count, in, NULL); p.parts = (int)count; break;
            case 277: v = tag_values(&t, type, count, in, NULL); p.samples = (int)v[0]; break;
            case 278: v = tag_values(&t, type, count, in, NULL); rows = v[0]; break;
            case 279: case 325: bc = tag_values(&t, type, count, in, NULL); break;
            case 317: v = tag_values(&t, type, count, in, NULL); p.predictor = (int)v[0]; break;
            case 322: v = tag_values(&t, type, count, in, NULL); p.tw = (int)v[0]; break;
            case 323: v = tag_values(&t, type, count, in, NULL); p.th = (int)v[0]; break;
            case 339: v = tag_values(&t, type, count, in, NULL); p.format = (int)v[0]; break;
            }
        }
        if (!p.tw) { p.tw = p.w; p.th = rows && rows < (u64)p.h ? (int)rows : p.h; }
        p.len = bc;
        if (p.w <= 0 || p.h <= 0 || p.w > 200000 || p.h > 200000 || !p.off || !p.len) fail("%s: damaged TIFF page", path);
        if (!thumb) PUSH(t, p);
        ifd = num(&t, e + n * (u64)es, t.big ? 8 : 4);
        mem_free(e);
        if (t.n > 200000) break;
    }
    if (!t.n) fail("%s has no images", path);
    /* ImageJ writes big stacks as one page followed by the raw planes */
    if (t.n == 1 && t.desc && str_starts(t.desc, "ImageJ=") && t.v[0].compression == 1) {
        char *s = strstr(t.desc, "images=");
        int k = s ? atoi(s + 7) : 1;
        Page p0 = t.v[0];
        u64 plane = (u64)p0.w * (u64)p0.h * (u64)(p0.bits / 8) * (u64)p0.samples;
        if (k > 1 && (i64)(p0.off[0] + plane * (u64)k) <= t.size) for (int i = 1; i < k; i++) {
            Page p = p0;
            p.off = NEW(u64, 1); p.len = NEW(u64, 1); p.parts = 1; p.th = p.h; p.tw = p.w;
            p.off[0] = p0.off[0] + plane * (u64)i; p.len[0] = plane;
            PUSH(t, p);
        }
    }
    return t;
}
static PType page_type(const Tiff *t, const Page *p) {
    if (p->samples != 1) fail("%s is a colour image; buddy needs one grey channel per plane", t->path);
    if (p->bits == 8) return p->format == 2 ? I8 : U8;
    if (p->bits == 16 && p->format != 3) return p->format == 2 ? I16 : U16;
    if (p->bits == 32) return p->format == 3 ? F32 : p->format == 2 ? I32 : U32;
    if (p->bits == 64) return p->format == 3 ? F64 : I64;
    fail("%s has %d-bit pixels, which buddy cannot read", t->path, p->bits);
}
static size_t lzw(const u8 *in, size_t n, u8 *out, size_t cap) {
    static TLS u16 prefix[4096], length[4096];
    static TLS u8 suffix[4096], first[4096];
    int next = 258, width = 9, prev = -1, bits = 0;
    u32 acc = 0;
    size_t o = 0;
    for (int i = 0; i < 256; i++) { suffix[i] = first[i] = (u8)i; length[i] = 1; }
    for (size_t p = 0;;) {
        while (bits < width) { if (p >= n) return o; acc = acc << 8 | in[p++]; bits += 8; }
        int c = (int)(acc >> (bits - width) & ((1u << width) - 1)); bits -= width;
        if (c == 257) return o;
        if (c == 256) { next = 258; width = 9; prev = -1; continue; }
        if (c > next || (c == next && prev < 0) || c >= 4096) fail("damaged LZW data");
        int k = c < next ? c : prev;
        size_t l = (size_t)length[k] + (c == next);
        u8 f = first[k];
        if (o + l <= cap) {
            size_t q = o + l;
            if (c == next) out[--q] = f;
            for (int s = k; q > o; s = prefix[s]) out[--q] = suffix[s];
        } else { l = 0; o = cap; }
        o += l;
        if (prev >= 0 && next < 4096) { prefix[next] = (u16)prev; suffix[next] = f; first[next] = first[prev]; length[next] = (u16)(length[prev] + 1); next++; }
        prev = c;
        if (next + 1 >= 1 << width && width < 12) width++;
        if (o >= cap) return o;
    }
}
static size_t packbits(const u8 *in, size_t n, u8 *out, size_t cap) {
    size_t o = 0;
    for (size_t p = 0; p < n && o < cap;) {
        int c = (int8_t)in[p++];
        if (c >= 0) { size_t k = MIN(MIN((size_t)c + 1, n - p), cap - o); memcpy(out + o, in + p, k); p += (size_t)c + 1; o += k; }
        else if (c != -128 && p < n) { size_t k = MIN((size_t)(1 - c), cap - o); memset(out + o, in[p++], k); o += k; }
    }
    return o;
}
static void read_page(Tiff *t, int index, void *dst) {
    Page *p = &t->v[index];
    int bs = p->bits / 8;
    size_t part = (size_t)p->tw * (size_t)p->th * (size_t)bs;
    int across = (p->w + p->tw - 1) / p->tw, down = (p->h + p->th - 1) / p->th;
    if (p->parts < across * down) fail("%s: damaged TIFF page", t->path);
    u8 *buf = mem_raw(part);
    for (int r = 0; r < down; r++) for (int c = 0; c < across; c++) {
        int k = r * across + c;
        int rows = MIN(p->th, p->h - r * p->th), cols = MIN(p->tw, p->w - c * p->tw);
        if ((i64)(p->off[k] + p->len[k]) > t->size) fail("%s: the TIFF file is cut short", t->path);
        if (p->compression == 1) {
            size_t n = MIN((size_t)p->len[k], part);
            if (n < part) memset(buf, 0, part);
            f_read(t->f, (i64)p->off[k], buf, n);
        } else {
            u8 *in = mem_raw((size_t)p->len[k] + 8);
            f_read(t->f, (i64)p->off[k], in, (size_t)p->len[k]);
            size_t got;
            if (p->compression == 8 || p->compression == 32946) got = inflate_to(in, (size_t)p->len[k], buf, part, true);
            else if (p->compression == 5) got = lzw(in, (size_t)p->len[k], buf, part);
            else if (p->compression == 32773) got = packbits(in, (size_t)p->len[k], buf, part);
            else fail("%s uses TIFF compression %d, which buddy cannot read; save it uncompressed, LZW or ZIP", t->path, p->compression);
            if (got < part) memset(buf + got, 0, part - got);
            mem_free(in);
        }
        if (t->be && bs > 1) for (size_t i = 0; i < part; i += (size_t)bs) for (int a = 0, b = bs - 1; a < b; a++, b--) { u8 x = buf[i + (size_t)a]; buf[i + (size_t)a] = buf[i + (size_t)b]; buf[i + (size_t)b] = x; }
        if (p->predictor == 2) for (int y = 0; y < rows; y++) {
            u8 *l = buf + (size_t)y * (size_t)p->tw * (size_t)bs;
            if (bs == 1) for (int x = 1; x < p->tw; x++) l[x] = (u8)(l[x] + l[x - 1]);
            else if (bs == 2) for (int x = 1; x < p->tw; x++) ((u16 *)(void *)l)[x] = (u16)(((u16 *)(void *)l)[x] + ((u16 *)(void *)l)[x - 1]);
            else if (bs == 4) for (int x = 1; x < p->tw; x++) ((u32 *)(void *)l)[x] += ((u32 *)(void *)l)[x - 1];
        } else if (p->predictor != 1) fail("%s uses a floating-point predictor, which buddy cannot read", t->path);
        for (int y = 0; y < rows; y++)
            memcpy((u8 *)dst + ((size_t)(r * p->th + y) * (size_t)p->w + (size_t)(c * p->tw)) * (size_t)bs, buf + (size_t)y * (size_t)p->tw * (size_t)bs, (size_t)cols * (size_t)bs);
    }
    mem_free(buf);
}
static int same_pages(const Tiff *t) {
    int n = 1;
    while (n < t->n && t->v[n].w == t->v[0].w && t->v[n].h == t->v[0].h && t->v[n].bits == t->v[0].bits && t->v[n].samples == t->v[0].samples) n++;
    return n;
}
typedef struct { Tiff *t; Arr out; int first, step; } ReadJob;
static void read_one(void *c, int i) { ReadJob *j = c; read_page(j->t, j->first + i * j->step, arr_plane(j->out, i)); }
Arr tiff_read_range(const char *path, int first, int count, int step) {
    Tiff t = tiff_open(path);
    if (count < 0) { first = 0; step = 1; count = same_pages(&t); }
    if (first < 0 || count < 1 || first + (count - 1) * step >= t.n) fail("%s has only %d planes", path, t.n);
    Arr a = arr_new(page_type(&t, &t.v[first]), count, t.v[first].h, t.v[first].w);
    ReadJob j = { &t, a, first, step };
    parallel_for(count, read_one, &j);
    f_close(t.f);
    return a;
}
Arr tiff_read(const char *path) { return tiff_read_range(path, 0, -1, 1); }
typedef struct { Tiff *t; Arr out; Mutex *m; int n; } MaxJob;
static void max_one(void *c, int i) {
    MaxJob *j = c;
    int k = cpu_count();
    Arr m = arr_new(j->out.type, 1, j->out.h, j->out.w), p = arr_new(j->out.type, 1, j->out.h, j->out.w);
    for (int z = i; z < j->n; z += k) { read_page(j->t, z, z == i ? m.p : p.p); if (z != i) max_into(m, p.p); }
    mutex_lock(j->m); max_into(j->out, m.p); mutex_unlock(j->m);
    arr_free(&m); arr_free(&p);
}
/* The projection of the last two stacks is kept: one run of step 3 asks for that of the DAPI stack twice (bud model,
   counting), and reading the whole stack again takes most of a second. A file is the same file when its path, size
   and time of writing are the same. */
#define KEPT 6
static struct { char *path; i64 size, time; Arr a; } kept[KEPT];
static Mutex *kept_lock;
static Arr tiff_read_max_file(const char *path);
static void keep(const char *path, i64 size, i64 time, Arr m) {
    size_t n = arr_count(m) * (size_t)type_size(m.type), len = strlen(path) + 1;
    void *pixels = malloc(n);                                 /* not memory of a TRY block: it stays for the life of the program */
    char *name = malloc(len);
    if (!pixels || !name) { free(pixels); free(name); return; }
    memcpy(pixels, m.p, n); memcpy(name, path, len);
    mutex_lock(kept_lock);
    int at = KEPT - 1;
    for (int i = 0; i < KEPT; i++) if (kept[i].path && !strcmp(kept[i].path, path)) { at = i; break; }
    free(kept[at].path); free(kept[at].a.p);
    for (int i = at; i > 0; i--) kept[i] = kept[i - 1];
    kept[0].path = name; kept[0].size = size; kept[0].time = time; kept[0].a = m; kept[0].a.p = pixels;
    mutex_unlock(kept_lock);
}
/* for who has just written the stack to `path` and has its projection at hand */
void tiff_keep_max(const char *path, Arr m) {
    if (!kept_lock) kept_lock = mutex_new();
    i64 size = file_size(path), time = file_time(path);
    if (time && m.p && m.d == 1) keep(path, size, time, m);
}
Arr tiff_read_max(const char *path) {
    if (!kept_lock) kept_lock = mutex_new();
    i64 size = file_size(path), time = file_time(path);
    Arr out = {0};
    mutex_lock(kept_lock);
    for (int i = 0; i < KEPT && !out.p; i++) if (kept[i].path && time && kept[i].size == size && kept[i].time == time && !strcmp(kept[i].path, path)) {
        out = arr_new(kept[i].a.type, 1, kept[i].a.h, kept[i].a.w);
        memcpy(out.p, kept[i].a.p, arr_count(out) * (size_t)type_size(out.type));
    }
    mutex_unlock(kept_lock);
    if (out.p) return out;
    out = tiff_read_max_file(path);
    if (time && file_size(path) == size && file_time(path) == time) keep(path, size, time, out);      /* not when it was written meanwhile */
    return out;
}
static Arr tiff_read_max_file(const char *path) {
    Tiff t = tiff_open(path);
    Arr a = arr_new(page_type(&t, &t.v[0]), 1, t.v[0].h, t.v[0].w);
    static Mutex *lock;
    if (!lock) lock = mutex_new();
    read_page(&t, 0, a.p);
    MaxJob j = { &t, a, lock, same_pages(&t) };
    parallel_for(MIN(cpu_count(), j.n), max_one, &j);
    f_close(t.f);
    return a;
}

/* axes and channel names, from the OME-XML, ImageJ or tifffile description */
static int xml_int(const char *s, const char *end, const char *name) {
    char pat[32]; snprintf(pat, sizeof pat, " %s=\"", name);
    const char *p = strstr(s, pat);
    return p && p < end ? atoi(p + strlen(pat)) : 0;
}
TiffInfo tiff_info(const char *path) {
    Tiff t = tiff_open(path);
    TiffInfo r = { .planes = same_pages(&t), .description = t.desc };
    r.plane0 = (Arr){ page_type(&t, &t.v[0]), 1, t.v[0].h, t.v[0].w, NULL };
    int na = 0;
#define AXIS(c, n) do { if ((n) > 1) { r.axes[na] = c; r.shape[na++] = (n); } } while (0)
    const char *px = t.desc ? strstr(t.desc, "<Pixels") : NULL;
    if (r.planes > 1 && px) {
        const char *end = strchr(px, '>'); if (!end) end = px + strlen(px);
        const char *o = strstr(px, "DimensionOrder=\"");
        const char *order = o && o < end ? o + 16 : "XYZCT";
        for (int i = 4; i >= 2; i--) { char nm[8]; snprintf(nm, sizeof nm, "Size%c", order[i]); AXIS(order[i], xml_int(px, end, nm)); }
    } else if (r.planes > 1 && t.desc && str_starts(t.desc, "ImageJ=")) {
        char *s;
        int f = (s = strstr(t.desc, "\nframes=")) ? atoi(s + 8) : 1, z = (s = strstr(t.desc, "\nslices=")) ? atoi(s + 8) : 1, c = (s = strstr(t.desc, "\nchannels=")) ? atoi(s + 10) : 1;
        if ((i64)f * z * c == r.planes) { AXIS('T', f); AXIS('Z', z); AXIS('C', c); }
    } else if (r.planes > 1 && t.desc && t.desc[0] == '{') {
        char *a = strstr(t.desc, "\"axes\": \"");
        char *s = strstr(t.desc, "\"shape\": [");
        if (a && s) {
            int shape[8] = {0}, n = 0;
            for (s += 10; n < 8 && *s && *s != ']'; n++) { shape[n] = (int)strtol(s, &s, 10); while (*s == ',' || *s == ' ') s++; }
            for (int i = 0; i < n - 2 && a[9 + i] != '"'; i++) AXIS(a[9 + i], shape[i]);
        }
    }
    i64 total = 1;
    for (int i = 0; i < na; i++) total *= r.shape[i];
    if (total != r.planes) { na = 0; memset(r.axes, 0, sizeof r.axes); }
    if (r.planes == 1 || na) { r.axes[na] = 'Y'; r.shape[na++] = r.plane0.h; r.axes[na] = 'X'; r.shape[na++] = r.plane0.w; }
    int nc = 1;
    for (int i = 0; i < na; i++) if (r.axes[i] == 'C') nc = r.shape[i];
    if (px) for (const char *p = px; (p = strstr(p, "<Channel")); p++) {
        const char *end = strchr(p, '>'), *q = strstr(p, " Name=\"");
        if (!end || !q || q > end) continue;
        q += 7;
        PUSH(r.channels, str_dupn(q, strcspn(q, "\"")));
    }
    if (r.channels.n != nc) r.channels.n = 0;
    f_close(t.f);
    return r;
}

/* ================================================================================================= TIFF, writing */
typedef struct { Arr a; u8 **v; size_t *n; int first; } ZipJob;
static void zip_one(void *c, int i) {
    ZipJob *j = c;
    j->v[i] = zlib_compress(arr_plane(j->a, j->first + i), (size_t)j->a.h * (size_t)j->a.w * (size_t)type_size(j->a.type), &j->n[i]);
}
static void add16(Buf *b, unsigned v) { u16 x = (u16)v; buf_add(b, &x, 2); }
static void add32(Buf *b, u64 v) { u32 x = (u32)v; buf_add(b, &x, 4); }
static void add64(Buf *b, u64 v) { buf_add(b, &v, 8); }

void tiff_write(const char *path, Arr a, const char *ome) {
    size_t plane = (size_t)a.h * (size_t)a.w * (size_t)type_size(a.type);
    bool big = plane * (size_t)a.d > 4000000000u;
    Buf desc = {0};
    if (ome) {
        static const char *const N[] = { "uint8", "int8", "uint16", "int16", "uint32", "int32", "float", "double", "int64" };
        buf_fmt(&desc, "<?xml version=\"1.0\" encoding=\"UTF-8\"?><OME xmlns=\"http://www.openmicroscopy.org/Schemas/OME/2016-06\" "
                "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xsi:schemaLocation=\"http://www.openmicroscopy.org/Schemas/OME/2016-06 "
                "http://www.openmicroscopy.org/Schemas/OME/2016-06/ome.xsd\" Creator=\"buddy desktop\"><Image ID=\"Image:0\" Name=\"Image0\">"
                "<Pixels ID=\"Pixels:0\" DimensionOrder=\"XYZCT\" Type=\"%s\" SizeX=\"%d\" SizeY=\"%d\" SizeZ=\"%d\" SizeC=\"1\" SizeT=\"1\">"
                "<Channel ID=\"Channel:0:0\" SamplesPerPixel=\"1\" Name=\"", N[a.type], a.w, a.h, a.d);
        for (const char *p = ome; *p; p++) switch (*p) { case '&': buf_str(&desc, "&amp;"); break; case '<': buf_str(&desc, "&lt;"); break; case '"': buf_str(&desc, "&quot;"); break; default: buf_add(&desc, p, 1); }
        buf_fmt(&desc, "\"><LightPath/></Channel><TiffData IFD=\"0\" PlaneCount=\"%d\"/></Pixels></Image></OME>", a.d);
    } else if (a.d > 1) buf_fmt(&desc, "{\"shape\": [%d, %d, %d]}", a.d, a.h, a.w);
    else buf_fmt(&desc, "{\"shape\": [%d, %d]}", a.h, a.w);
    /* written next to the file first, so a stop halfway never leaves a damaged one */
    char *tmp = str_fmt("%s.part", path);
    File *f = f_open(tmp, "w");
    Buf h = {0};
    buf_str(&h, "II");
    if (big) { add16(&h, 43); add16(&h, 8); add16(&h, 0); add64(&h, 16); } else { add16(&h, 42); add32(&h, 8); }
    u64 pos = h.n;
    f_write(f, h.v, h.n);
    int batch = ome ? MAX(cpu_count() * 2, 1) : 1;
    for (int z0 = 0; z0 < a.d; z0 += batch) {
        int k = MIN(batch, a.d - z0);
        u8 *v[128]; size_t n[128];
        k = MIN(k, 128);
        if (ome) { ZipJob j = { a, v, n, z0 }; parallel_for(k, zip_one, &j); }
        else { v[0] = arr_plane(a, z0); n[0] = plane; }
        for (int i = 0; i < k; i++) {
            int z = z0 + i, ntags = 11 + (z == 0);
            int es = big ? 20 : 12;
            u64 dirsize = (big ? 8u : 2u) + (u64)ntags * (u64)es + (big ? 8u : 4u);
            u64 desc_at = pos + dirsize, dl = z == 0 ? desc.n + 1 : 0;
            u64 data_at = (desc_at + dl + 15) & ~(u64)15, next = (data_at + n[i] + 15) & ~(u64)15;
            h.n = 0;
            if (big) add64(&h, (u64)ntags); else add16(&h, (unsigned)ntags);
#define TAG(id, type, count, val) do { add16(&h, id); add16(&h, type); if (big) { add64(&h, count); add64(&h, val); } else { add32(&h, count); add32(&h, val); } } while (0)
            u64 bits = 8 * (u64)type_size(a.type), fmt = a.type == F32 || a.type == F64 ? 3 : a.type == I8 || a.type == I16 || a.type == I32 || a.type == I64 ? 2 : 1;
            TAG(256, 4, 1, (u64)a.w); TAG(257, 4, 1, (u64)a.h); TAG(258, 3, 1, bits); TAG(259, 3, 1, ome ? 8u : 1u); TAG(262, 3, 1, 1u);
            if (z == 0) TAG(270, 2, dl, desc_at);
            TAG(273, big ? 16 : 4, 1, data_at); TAG(277, 3, 1, 1u); TAG(278, 4, 1, (u64)a.h); TAG(279, big ? 16 : 4, 1, (u64)n[i]); TAG(284, 3, 1, 1u); TAG(339, 3, 1, fmt);
            u64 link = z + 1 < a.d ? next : 0;
            if (big) add64(&h, link); else add32(&h, link);
            if (z == 0) buf_add(&h, desc.v, desc.n + 1);
            while (pos + h.n < data_at) buf_add(&h, "", 1);
            f_write(f, h.v, h.n);
            f_write(f, v[i], n[i]);
            static const u8 zero[16];
            f_write(f, zero, (size_t)(next - data_at - n[i]));
            pos = next;
            if (ome) mem_free(v[i]);
        }
        if (k < batch) z0 -= batch - k;                       /* (batch larger than 128) */
        if (z0 + batch >= a.d) break;
    }
    f_close(f);
    mem_free(h.v); mem_free(desc.v);
    file_delete(path);
    if (!file_rename(tmp, path)) fail("cannot replace %s (is it open in another program?)", path);
    mem_free(tmp);
}

/* ================================================================================================= .npy */
Table npy_read(const char *path) {
    size_t n;
    u8 *p = file_read(path, &n);
    if (n < 12 || memcmp(p, "\x93NUMPY", 6)) fail("%s is not a NumPy file", path);
    size_t hl = p[6] == 1 ? p[8] | (size_t)p[9] << 8 : p[8] | (size_t)p[9] << 8 | (size_t)p[10] << 16 | (size_t)p[11] << 24, at = p[6] == 1 ? 10 : 12;
    if (at + hl > n) fail("%s is damaged", path);
    char *h = str_dupn((char *)p + at, hl), *d = strstr(h, "'descr': '"), *s = strstr(h, "'shape': (");
    if (!d || !s || strstr(h, "'fortran_order': True")) fail("%s: this kind of NumPy file is not supported", path);
    long r = strtol(s + 10, &s, 10), c = 1;
    if (*s == ',') { s++; while (*s == ' ') s++; if (*s != ')') c = strtol(s, &s, 10); }
    char kind = d[11]; int size = atoi(d + 12);
    Table t = { NEW(i64, (size_t)r * (size_t)c + 1), (int)r, (int)c };
    const u8 *q = p + at + hl;
    if (at + hl + (size_t)r * (size_t)c * (size_t)size > n) fail("%s is damaged", path);
    for (long i = 0; i < r * c; i++, q += size) {
        if (kind == 'i' && size == 8) memcpy(&t.v[i], q, 8);
        else if (kind == 'i' && size == 4) { i32 x; memcpy(&x, q, 4); t.v[i] = x; }
        else if (kind == 'u' && size == 2) { u16 x; memcpy(&x, q, 2); t.v[i] = x; }
        else if (kind == 'f' && size == 8) { double x; memcpy(&x, q, 8); t.v[i] = (i64)x; }
        else if (kind == 'f' && size == 4) { float x; memcpy(&x, q, 4); t.v[i] = (i64)x; }
        else fail("%s: this kind of NumPy file is not supported", path);
    }
    mem_free(p);
    return t;
}
void npy_write(const char *path, Table t) {
    Buf b = {0};
    buf_add(&b, "\x93NUMPY\x01\x00\x00\x00", 10);
    buf_fmt(&b, "{'descr': '<i8', 'fortran_order': False, 'shape': (%d, %d), }", t.n, t.cols);
    while ((b.n + 1) % 64) buf_str(&b, " ");
    buf_str(&b, "\n");
    u16 l = (u16)(b.n - 10);
    memcpy(b.v + 8, &l, 2);
    if (t.n) buf_add(&b, t.v, sizeof(i64) * (size_t)t.n * (size_t)t.cols);
    file_write(path, b.v, b.n);
    mem_free(b.v);
}

/* ================================================================================================= CSV */
Csv csv_read(const char *path) {
    char *s = (char *)file_read(path, NULL), *p = s;
    if (!strncmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    Csv c = {0};
    struct { char ***v; int n, cap; } rows = {0};
    while (*p) {
        StrList l = {0};
        for (;;) {
            Buf b = {0};
            buf_add(&b, "", 0);
            if (*p == '"') {
                for (p++; *p && !(*p == '"' && p[1] != '"'); p++) { if (*p == '"') p++; buf_add(&b, p, 1); }
                if (*p) p++;
            } else { size_t k = strcspn(p, ",\r\n"); buf_add(&b, p, k); p += k; }
            PUSH(l, b.v);
            if (*p != ',') break;
            p++;
        }
        while (*p == '\r' || *p == '\n') p++;
        if (!c.names.n) c.names = l;
        else { while (l.n < c.names.n) PUSH(l, str_dup("")); PUSH(rows, l.v); }
    }
    c.cell = rows.v; c.rows = rows.n;
    mem_free(s);
    return c;
}
int csv_col(const Csv *c, const char *name) { for (int i = 0; i < c->names.n; i++) if (!strcmp(c->names.v[i], name)) return i; return -1; }
double csv_num(const Csv *c, int row, int col, double f) { if (col < 0 || !*c->cell[row][col]) return f; return strtod(c->cell[row][col], NULL); }
void csv_field(Buf *b, const char *s, bool first) {
    if (!first) buf_str(b, ",");
    if (!strpbrk(s, ",\"\r\n")) { buf_str(b, s); return; }
    buf_str(b, "\"");
    for (; *s; s++) { if (*s == '"') buf_str(b, "\""); buf_add(b, s, 1); }
    buf_str(b, "\"");
}
