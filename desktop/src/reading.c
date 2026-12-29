#include <stdio.h>
#include <stdlib.h>
#include "reading.h"
#include "vsi.h"

/* ====================================================================== TIFF files laid out as tifffile writes them
   Python writes the files of an image folder with tifffile (skimage.io.imsave calls it too). The two writers here put
   the same directories into the file: the same tags with the same types in the same order, the same strips, the
   values that do not fit into a directory entry in the same places. A file from tiff_save_plain is the same file
   byte for byte; one from tiff_save_ome differs in the compressed bytes, the UUID and where the OME-XML is. */
enum { T_ASCII = 2, T_SHORT = 3, T_LONG = 4, T_RATIONAL = 5, T_LONG8 = 16 };
typedef struct { int code, type; u64 count; const void *far; size_t bytes; u8 near[8]; } Tag;     /* the value: far, or near when far is NULL */
typedef struct { Tag v[16]; int n; bool big; } Dir;
static const char SOFTWARE[] = "tifffile.py";             /* tag 305, as in the files Python buddy writes */

static void tag_num(Dir *d, int code, int type, u64 value) {
    Tag *t = &d->v[d->n++];
    *t = (Tag){ .code = code, .type = type, .count = 1, .bytes = type == T_SHORT ? 2 : type == T_LONG ? 4 : 8 };
    memcpy(t->near, &value, t->bytes);
}
static void tag_far(Dir *d, int code, int type, u64 count, const void *p, size_t bytes) {
    d->v[d->n++] = (Tag){ .code = code, .type = type, .count = count, .far = p, .bytes = bytes };
}
static size_t dir_head(const Dir *d) { return (d->big ? 8u : 2u) + (size_t)d->n * (d->big ? 20u : 12u) + (d->big ? 8u : 4u); }
static size_t dir_size(const Dir *d) {                    /* with the values behind it, an even number */
    size_t n = dir_head(d), room = d->big ? 8 : 4;
    for (int i = 0; i < d->n; i++) if (d->v[i].bytes > room) { n += n & 1; n += d->v[i].bytes; }
    return n + (n & 1);
}
static void add_n(Buf *b, u64 v, int bytes) { buf_add(b, &v, (size_t)bytes); }
/* Adds a directory to b. at: its place in the file. shared: the directory whose copy of the values behind it the
   entries point to (tifffile points the pages after the second one at the second one's); the strip offsets and
   sizes are always the directory's own. next: the directory after this one, or 0. */
static void dir_add(Buf *b, const Dir *d, u64 at, u64 shared, u64 next) {
    size_t start = b->n, tail = dir_head(d), room = d->big ? 8 : 4;
    add_n(b, (u64)d->n, d->big ? 8 : 2);
    for (int i = 0; i < d->n; i++) {
        const Tag *t = &d->v[i];
        add_n(b, (u64)t->code, 2); add_n(b, (u64)t->type, 2); add_n(b, t->count, (int)room);
        if (t->bytes <= room) {
            u8 v[8] = {0};
            memcpy(v, t->far ? t->far : t->near, t->bytes);
            buf_add(b, v, room);
        } else {
            tail += tail & 1;
            add_n(b, (t->code == 273 || t->code == 279 ? at : shared) + tail, (int)room);
            tail += t->bytes;
        }
    }
    add_n(b, next, (int)room);
    for (int i = 0; i < d->n; i++) {
        const Tag *t = &d->v[i];
        if (t->bytes <= room) continue;
        if ((b->n - start) & 1) buf_add(b, "", 1);
        buf_add(b, t->far ? t->far : t->near, t->bytes);
    }
    if ((b->n - start) & 1) buf_add(b, "", 1);
}
/* The tags of one page. off / cnt: room for the strip offsets and sizes (8 bytes each), filled in by the caller
   before dir_add. desc: the ImageDescription of the first page (desc_count characters with the 0), NULL on the others. */
static Dir page_dir(Arr a, bool big, bool zip, int rows, int strips, const u8 *off, const u8 *cnt, const Buf *desc, size_t desc_count) {
    Dir d = { .big = big };
    size_t word = big ? 8 : 4;
    tag_num(&d, 256, T_LONG, (u64)a.w);
    tag_num(&d, 257, T_LONG, (u64)a.h);
    tag_num(&d, 258, T_SHORT, 8u * (u64)type_size(a.type));
    tag_num(&d, 259, T_SHORT, zip ? 8 : 1);
    tag_num(&d, 262, T_SHORT, 1);                                   /* 0 is black */
    if (desc) tag_far(&d, 270, T_ASCII, desc_count, desc->v, desc->n);
    tag_far(&d, 273, big ? T_LONG8 : T_LONG, (u64)strips, off, (size_t)strips * word);
    tag_num(&d, 277, T_SHORT, 1);
    tag_num(&d, 278, T_LONG, (u64)rows);
    if (strips == 1) tag_far(&d, 279, big ? T_LONG8 : T_LONG, 1, cnt, word);
    else tag_far(&d, 279, T_LONG, (u64)strips, cnt, (size_t)strips * 4);
    tag_num(&d, 282, T_RATIONAL, (u64)1 << 32 | 1);                 /* resolution 1 / 1, no unit */
    tag_num(&d, 283, T_RATIONAL, (u64)1 << 32 | 1);
    tag_num(&d, 296, T_SHORT, 1);
    if (desc) tag_far(&d, 305, T_ASCII, sizeof SOFTWARE, SOFTWARE, sizeof SOFTWARE);
    bool whole = a.type == I8 || a.type == I16 || a.type == I32 || a.type == I64, real = a.type == F32 || a.type == F64;
    if (whole || real) tag_num(&d, 339, T_SHORT, real ? 3 : 2);
    return d;
}
static void put_n(u8 *p, size_t bytes, u64 v) { memcpy(p, &v, bytes); }
static bool needs_big(size_t bytes) { return (u64)bytes > 4294967296u - 33554432u; }     /* tifffile: more than 4 GB - 32 MB of pixels */
static void tiff_header(Buf *h, bool big) {
    buf_str(h, "II");
    if (big) { add_n(h, 43, 2); add_n(h, 8, 2); add_n(h, 0, 2); add_n(h, 16, 8); }
    else { add_n(h, 42, 2); add_n(h, 8, 4); }
}
/* written next to the file first, so a stop halfway never leaves a damaged one */
static void replace_file(char *part, const char *path) {
    file_delete(path);
    if (!file_rename(part, path)) fail("cannot replace %s (is it open in another program?)", path);
    mem_free(part);
}

/* What skimage.io.imsave(path, a) writes: one strip per page, not compressed, {"shape": [...]} as the description.
   (imsave stores a stack of 3 or 4 planes, or an image 3 or 4 pixels wide, as a colour image; that is not copied.) */
void tiff_save_plain(const char *path, Arr a, bool stack) {
    if (!a.p || a.d < 1 || a.h < 1 || a.w < 1) fail("%s: no image to save", path);
    int planes = stack ? a.d : 1;
    size_t plane = (size_t)a.h * (size_t)a.w * (size_t)type_size(a.type);
    bool big = needs_big(plane * (size_t)planes);
    size_t word = big ? 8 : 4;
    Buf desc = {0}, h = {0};
    if (stack) buf_fmt(&desc, "{\"shape\": [%d, %d, %d]}", a.d, a.h, a.w);
    else buf_fmt(&desc, "{\"shape\": [%d, %d]}", a.h, a.w);
    size_t count = desc.n + 1;
    static const char zeros[16];
    buf_add(&desc, zeros, 16);                                      /* tifffile leaves 16 bytes of room behind it */
    u8 off[8] = {0}, cnt[8] = {0};
    tiff_header(&h, big);
    Dir d = page_dir(a, big, false, a.h, 1, off, cnt, &desc, count);
    u64 at = h.n, data = (at + dir_size(&d) + 15) & ~(u64)15, end = data + (u64)plane * (u64)planes, rest = end + (end & 1);
    put_n(off, word, data); put_n(cnt, word, plane);
    dir_add(&h, &d, at, at, planes > 1 ? rest : 0);
    while (h.n < data) buf_add(&h, "", 1);
    char *part = str_fmt("%s.part", path);
    File *f = f_open(part, "w");
    f_write(f, h.v, h.n);
    f_write(f, a.p, plane * (size_t)planes);
    if (planes > 1) {                                               /* the directories of the other pages, at the end */
        h.n = 0;
        if (end & 1) buf_add(&h, "", 1);
        Dir r = page_dir(a, big, false, a.h, 1, off, cnt, NULL, 0);
        u64 size = dir_size(&r);
        for (int z = 1; z < planes; z++) {
            u64 here = rest + (u64)(z - 1) * size;
            put_n(off, word, data + (u64)z * (u64)plane);
            dir_add(&h, &r, here, rest, z + 1 < planes ? here + size : 0);
        }
        f_write(f, h.v, h.n);
    }
    f_close(f);
    mem_free(h.v); mem_free(desc.v);
    replace_file(part, path);
}

/* ---- a zlib stream, made fast ----
   Step 1 spends its time here: four stacks of 435 MB are compressed. Camera images are noise in the low byte of every
   pixel and nearly constant in the high byte, so what makes them smaller is the Huffman code, not repeated strings.
   This writer therefore looks for repeats less and less often while it finds none (and at every byte again once it
   found one, as in dark or masked areas), and writes one Huffman block per 256 KB. zlib_compress of deflate.c
   looks at every byte: about the same size, a fifth of the speed on such images. Any zlib reads the result. */
static const u16 LEN_BASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const u8 LEN_EXTRA[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const u16 DIST_BASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const u8 DIST_EXTRA[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
typedef struct { u8 *v; size_t n; u64 acc; int k; } BitOut;
/* at most 56 bits may be put between two bit_flush; the buffer always has 8 bytes of room */
static inline void bit_put(BitOut *b, u64 v, int n) { b->acc |= v << b->k; b->k += n; }
static inline void bit_flush(BitOut *b) { memcpy(b->v + b->n, &b->acc, 8); b->n += (size_t)(b->k >> 3); b->acc >>= b->k & ~7; b->k &= 7; }
/* code lengths (at most `limit` bits) from symbol counts: Huffman's algorithm, with the counts flattened until it fits */
static void huff_lengths(const u32 *count, int n, int limit, u8 *len) {
    u32 c[288];
    memcpy(c, count, sizeof(u32) * (size_t)n);
    for (;;) {
        struct { u32 w; int sym; } leaf[288];
        int m = 0, parent[576];
        for (int i = 0; i < n; i++) { len[i] = 0; if (c[i]) { int j = m++; while (j && leaf[j - 1].w > c[i]) { leaf[j] = leaf[j - 1]; j--; } leaf[j].w = c[i]; leaf[j].sym = i; } }
        if (m == 0) return;
        if (m == 1) { len[leaf[0].sym] = 1; return; }
        u32 inner[288];
        int i = 0, j = 0;
        for (int used = 0; used < m - 1; used++) {                  /* the two lightest become one, m - 1 times */
            u32 w = 0;
            for (int t = 0; t < 2; t++) {
                if (i < m && (j >= used || leaf[i].w <= inner[j])) { w += leaf[i].w; parent[i++] = m + used; }
                else { w += inner[j]; parent[m + j++] = m + used; }
            }
            inner[used] = w;
        }
        int depth[576], worst = 0;
        depth[2 * m - 2] = 0;
        for (int k = 2 * m - 3; k >= 0; k--) { depth[k] = depth[parent[k]] + 1; if (k < m) worst = MAX(worst, depth[k]); }
        if (worst <= limit) { for (int k = 0; k < m; k++) len[leaf[k].sym] = (u8)depth[k]; return; }
        for (int k = 0; k < n; k++) if (c[k]) c[k] = (c[k] >> 2) + 1;
    }
}
static void huff_codes(const u8 *len, int n, u16 *code) {        /* the codes, first bit lowest, as deflate wants them */
    int count[16] = {0}, next[16] = {0};
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (int i = 1; i < 16; i++) next[i] = (next[i - 1] + count[i - 1]) << 1;
    for (int i = 0; i < n; i++) {
        unsigned c = (unsigned)next[len[i]]++, r = 0;
        for (int k = 0; k < len[i]; k++) { r = r << 1 | (c & 1); c >>= 1; }
        code[i] = len[i] ? (u16)r : 0;
    }
}
/* min_repeat: repeats shorter than this are left alone. 6 for 8- and 16-bit pixels: shorter ones are chance there, cost
   more bits than they save and make the search slow. 4 for 32-bit pixels and more, where 4 bytes are one whole pixel. */
static u8 *zip_fast(const u8 *in, size_t n, size_t min_repeat, size_t *out_n) {
    enum { HASH_BITS = 15, BLOCK = 1 << 18 };
    static const u8 ORDER[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    BitOut b = { NEW_RAW(u8, n + 5 * (n / 65535 + n / BLOCK + 2) + 64), 0, 0, 0 };
    i32 *head = NEW_RAW(i32, 1 << HASH_BITS);
    u32 *tok = NEW_RAW(u32, BLOCK / 2 + 8);                         /* pairs: bytes written as they are, then a repeat (length << 16 | distance - 1) */
    u8 len_sym[259], dist_sym[512];
    memset(head, 0xff, sizeof(i32) << HASH_BITS);
    for (int i = 0; i < 29; i++) for (int l = LEN_BASE[i]; l < (i < 28 ? LEN_BASE[i + 1] : 259); l++) len_sym[l] = (u8)i;
    len_sym[258] = 28;
    for (int i = 0; i < 30; i++) for (int d = DIST_BASE[i] - 1; d < (i < 29 ? DIST_BASE[i + 1] - 1 : 32768); d += d < 256 ? 1 : 128) dist_sym[d < 256 ? d : 256 + (d >> 7)] = (u8)i;
#define DIST_SYM(d) dist_sym[(d) <= 256 ? (d) - 1 : 256 + (((d) - 1) >> 7)]
    bit_put(&b, 0x78, 8); bit_put(&b, 0x01, 8); bit_flush(&b);
    for (size_t start = 0; start < n || !start; start += BLOCK) {
        size_t end = MIN(start + BLOCK, n), pos = start, lit = start;
        bool last = end == n;
        u32 hist[4][256], cl[286] = {0}, cd[30] = {0};
        int nt = 0;
        unsigned miss = 0;
        memset(hist, 0, sizeof hist);
        while (pos + 4 <= end) {
            u32 w, x = 0;
            memcpy(&w, in + pos, 4);
            u32 h = w * 2654435761u >> (32 - HASH_BITS);
            i32 from = head[h];
            head[h] = (i32)pos;
            if (from >= 0 && pos - (size_t)from <= 32768) memcpy(&x, in + from, 4);
            if (from >= 0 && pos - (size_t)from <= 32768 && x == w) {
                size_t l = 4, most = MIN(end - pos, 258), d = pos - (size_t)from;
                while (l < most && in[(size_t)from + l] == in[pos + l]) l++;
                if (l < min_repeat) { pos += 1 + MIN(miss >> 5, 15); miss++; continue; }
                tok[nt++] = (u32)(pos - lit); tok[nt++] = (u32)l << 16 | (u32)(d - 1);
                cl[257 + len_sym[l]]++; cd[DIST_SYM(d)]++;
                pos += l; lit = pos; miss = 0;
            } else { pos += 1 + MIN(miss >> 5, 15); miss++; }
        }
        tok[nt++] = (u32)(end - lit); tok[nt++] = 0;
        const u8 *p = in + start;
        for (int t = 0; t < nt; t += 2) {
            const u8 *e = p + tok[t];
            for (; p + 4 <= e; p += 4) { hist[0][p[0]]++; hist[1][p[1]]++; hist[2][p[2]]++; hist[3][p[3]]++; }
            for (; p < e; p++) hist[0][*p]++;
            p += tok[t + 1] >> 16;
        }
        for (int i = 0; i < 256; i++) cl[i] = hist[0][i] + hist[1][i] + hist[2][i] + hist[3][i];
        cl[256] = 1;
        u8 len[286 + 30] = {0}, clen[19] = {0};
        u16 code[286], dcode[30], ccode[19];
        huff_lengths(cl, 286, 15, len);
        int nl = 286, nd = 30, nc = 19, nr = 0;
        while (nl > 257 && !len[nl - 1]) nl--;
        huff_lengths(cd, 30, 15, len + nl);
        while (nd > 1 && !len[nl + nd - 1]) nd--;
        huff_codes(len, nl, code); huff_codes(len + nl, nd, dcode);
        struct { u8 sym, extra, bits; } head_sym[320];                  /* the code lengths, runs of zeros written short */
        u32 cc[19] = {0};
        for (int i = 0; i < nl + nd;) {
            int run = 1;
            while (!len[i] && i + run < nl + nd && !len[i + run] && run < 138) run++;
            if (run >= 11) { head_sym[nr].sym = 18; head_sym[nr].extra = (u8)(run - 11); head_sym[nr].bits = 7; }
            else if (run >= 3) { head_sym[nr].sym = 17; head_sym[nr].extra = (u8)(run - 3); head_sym[nr].bits = 3; }
            else { run = 1; head_sym[nr].sym = len[i]; head_sym[nr].extra = 0; head_sym[nr].bits = 0; }
            cc[head_sym[nr++].sym]++;
            i += run;
        }
        int kinds = 0;
        for (int i = 0; i < 19; i++) kinds += cc[i] != 0;
        if (kinds < 2) cc[cc[0] ? 1 : 0] = 1;                       /* this code must be complete: two symbols at least */
        huff_lengths(cc, 19, 7, clen); huff_codes(clen, 19, ccode);
        while (nc > 4 && !clen[ORDER[nc - 1]]) nc--;
        u64 bits = 17 + 3 * (u64)nc;
        for (int i = 0; i < nr; i++) bits += (u64)clen[head_sym[i].sym] + head_sym[i].bits;
        for (int i = 0; i < nl; i++) bits += (u64)cl[i] * (len[i] + (i > 256 ? LEN_EXTRA[i - 257] : 0));
        for (int i = 0; i < nd; i++) bits += (u64)cd[i] * (len[nl + i] + DIST_EXTRA[i]);
        if ((bits + 7) / 8 >= (u64)(end - start) + 5 * ((end - start) / 65535 + 1)) {      /* nothing gained: as it is */
            for (size_t q = start; q < end || q == start;) {
                size_t k = MIN(end - q, 65535);
                bit_put(&b, last && q + k == end, 1); bit_put(&b, 0, 2);
                b.k = (b.k + 7) & ~7;
                bit_flush(&b);
                u16 size = (u16)k, not = (u16)~size;
                memcpy(b.v + b.n, &size, 2); memcpy(b.v + b.n + 2, &not, 2); memcpy(b.v + b.n + 4, in + q, k);
                b.n += 4 + k; q += k;
                if (!k) break;
            }
            continue;
        }
        bit_put(&b, last, 1); bit_put(&b, 2, 2); bit_put(&b, (unsigned)nl - 257, 5); bit_put(&b, (unsigned)nd - 1, 5); bit_put(&b, (unsigned)nc - 4, 4);
        bit_flush(&b);
        for (int i = 0; i < nc; i++) { bit_put(&b, clen[ORDER[i]], 3); bit_flush(&b); }
        for (int i = 0; i < nr; i++) { bit_put(&b, ccode[head_sym[i].sym], clen[head_sym[i].sym]); bit_put(&b, head_sym[i].extra, head_sym[i].bits); bit_flush(&b); }
        u32 lit_code[256];                                          /* code | length << 16 */
        for (int i = 0; i < 256; i++) lit_code[i] = code[i] | (u32)len[i] << 16;
        p = in + start;
        for (int t = 0; t < nt; t += 2) {
            const u8 *e = p + tok[t];
            for (; p + 3 <= e; p += 3) {
                u32 c0 = lit_code[p[0]], c1 = lit_code[p[1]], c2 = lit_code[p[2]];
                bit_put(&b, c0 & 0xffff, (int)(c0 >> 16)); bit_put(&b, c1 & 0xffff, (int)(c1 >> 16)); bit_put(&b, c2 & 0xffff, (int)(c2 >> 16));
                bit_flush(&b);
            }
            for (; p < e; p++) { bit_put(&b, code[*p], len[*p]); bit_flush(&b); }
            unsigned l = tok[t + 1] >> 16, d = (tok[t + 1] & 0xffff) + 1;
            if (!l) break;
            int ls = len_sym[l], ds = DIST_SYM(d);
            bit_put(&b, code[257 + ls], len[257 + ls]); bit_put(&b, l - LEN_BASE[ls], LEN_EXTRA[ls]);
            bit_put(&b, dcode[ds], len[nl + ds]); bit_put(&b, d - DIST_BASE[ds], DIST_EXTRA[ds]);
            bit_flush(&b);
            p += l;
        }
        bit_put(&b, code[256], len[256]);
        bit_flush(&b);
    }
#undef DIST_SYM
    if (b.k) { b.k = 8; bit_flush(&b); }
    u32 s1 = 1, s2 = 0;                                             /* Adler-32 of the bytes */
    for (size_t i = 0; i < n;) { size_t e = MIN(i + 5552, n); for (; i < e; i++) { s1 += in[i]; s2 += s1; } s1 %= 65521; s2 %= 65521; }
    b.v[b.n++] = (u8)(s2 >> 8); b.v[b.n++] = (u8)s2; b.v[b.n++] = (u8)(s1 >> 8); b.v[b.n++] = (u8)s1;
    mem_free(head); mem_free(tok);
    *out_n = b.n;
    return b.v;
}

typedef struct { Arr a; int first, rows, per_plane; u8 **v; size_t *n; } ZipJob;
static void zip_strip(void *c, int i) {
    ZipJob *j = c;
    int y0 = i % j->per_plane * j->rows, rows = MIN(j->rows, j->a.h - y0);
    size_t row = (size_t)j->a.w * (size_t)type_size(j->a.type);
    j->v[i] = zip_fast((const u8 *)arr_plane(j->a, j->first + i / j->per_plane) + (size_t)y0 * row, (size_t)rows * row, type_size(j->a.type) < 4 ? 6 : 4, &j->n[i]);
}
static void xml_text(Buf *b, const char *s) {
    for (; *s; s++) switch (*s) {
        case '&': buf_str(b, "&amp;"); break;
        case '<': buf_str(b, "&lt;"); break;
        case '>': buf_str(b, "&gt;"); break;
        case '"': buf_str(b, "&quot;"); break;                      /* (tifffile leaves it as it is, which no XML reader accepts) */
        default: buf_add(b, s, 1);
    }
}
static void uuid_text(char out[40]) {
    static u64 counter;
    double t = now();
    u64 x, v[2];
    memcpy(&x, &t, 8);
    x ^= (u64)(size_t)out * 0x9E3779B97F4A7C15u + ++counter;
    for (int i = 0; i < 2; i++) { x += 0x9E3779B97F4A7C15u; u64 z = x; z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9u; z = (z ^ z >> 27) * 0x94D049BB133111EBu; v[i] = z ^ z >> 31; }
    snprintf(out, 40, "%08x-%04x-4%03x-%04x-%012llx", (unsigned)(v[0] >> 32), (unsigned)(v[0] >> 16 & 0xffff), (unsigned)(v[0] & 0xfff),
             (unsigned)(0x8000 | (v[1] >> 48 & 0x3fff)), (unsigned long long)(v[1] & 0xffffffffffffu));
}
/* What tifffile.imwrite(path, a, ome=True, compression="zlib", metadata={"axes": "ZYX", "Channel": {"Name": [channel]}})
   writes: one directory per plane, strips of about 256 KB, each a zlib stream. The planes are compressed on all cores,
   a few at a time, so the memory needed besides the stack stays small. (That is why the OME-XML is behind the first
   directory here; tifffile puts it at the end of the file.) */
void tiff_save_ome(const char *path, Arr a, const char *channel) {
    static const char *const N[] = { "uint8", "int8", "uint16", "int16", "uint32", "int32", "float", "double", NULL };
    if (!a.p || a.d < 1 || a.h < 1 || a.w < 1) fail("%s: no image to save", path);
    if (!N[a.type]) fail("%s: 64-bit whole numbers cannot be stored in an OME-TIFF", path);
    size_t row = (size_t)a.w * (size_t)type_size(a.type), plane = row * (size_t)a.h;
    bool big = needs_big(plane * (size_t)a.d);
    size_t word = big ? 8 : 4;
    int rows = (int)MIN((size_t)a.h, MAX((size_t)262144 / row, 1)), per_plane = (a.h + rows - 1) / rows;
    char uuid[40];
    uuid_text(uuid);
    Buf desc = {0}, h = {0};
    buf_fmt(&desc, "<?xml version=\"1.0\" encoding=\"UTF-8\"?><OME xmlns=\"http://www.openmicroscopy.org/Schemas/OME/2016-06\" "
            "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xsi:schemaLocation=\"http://www.openmicroscopy.org/Schemas/OME/2016-06 "
            "http://www.openmicroscopy.org/Schemas/OME/2016-06/ome.xsd\" UUID=\"urn:uuid:%s\" Creator=\"buddy desktop\">"
            "<Image ID=\"Image:0\" Name=\"Image0\"><Pixels ID=\"Pixels:0\" DimensionOrder=\"XYCZT\" Type=\"%s\" SizeX=\"%d\" SizeY=\"%d\" "
            "SizeC=\"1\" SizeZ=\"%d\" SizeT=\"1\"><Channel ID=\"Channel:0:0\" SamplesPerPixel=\"1\" Name=\"", uuid, N[a.type], a.w, a.h, a.d);
    xml_text(&desc, channel ? channel : "");
    buf_fmt(&desc, "\"><LightPath/></Channel><TiffData IFD=\"0\" PlaneCount=\"%d\"/></Pixels></Image></OME>", a.d);
    buf_add(&desc, "", 1);
    u8 *off = NEW(u8, (size_t)per_plane * 8), *cnt = NEW(u8, (size_t)per_plane * 8);
    int batch = CLAMP((4 * cpu_count() + per_plane - 1) / per_plane, 1, 64);        /* planes compressed at a time */
    u8 **v = NEW(u8 *, (size_t)batch * (size_t)per_plane);
    size_t *n = NEW(size_t, (size_t)batch * (size_t)per_plane);
    char *part = str_fmt("%s.part", path);
    File *f = f_open(part, "w");
    tiff_header(&h, big);
    f_write(f, h.v, h.n);
    u64 pos = h.n, second = 0;
    for (int z0 = 0; z0 < a.d; z0 += batch) {
        int k = MIN(batch, a.d - z0);
        ZipJob j = { a, z0, rows, per_plane, v, n };
        parallel_for(k * per_plane, zip_strip, &j);
        for (int i = 0; i < k; i++) {
            int z = z0 + i;
            u8 **strip = v + (size_t)i * (size_t)per_plane;
            size_t *bytes = n + (size_t)i * (size_t)per_plane;
            Dir d = page_dir(a, big, true, rows, per_plane, off, cnt, z ? NULL : &desc, desc.n);
            u64 data = (pos + dir_size(&d) + 15) & ~(u64)15, end = data;
            for (int s = 0; s < per_plane; s++) {
                put_n(off + (size_t)s * word, word, end);
                put_n(cnt + (size_t)s * (per_plane == 1 ? word : 4), per_plane == 1 ? word : 4, bytes[s]);
                end += bytes[s];
            }
            u64 next = z + 1 < a.d ? end + (end & 1) : 0;
            if (z == 1) second = pos;
            h.n = 0;
            dir_add(&h, &d, pos, z < 2 ? pos : second, next);
            while (pos + h.n < data) buf_add(&h, "", 1);
            f_write(f, h.v, h.n);
            for (int s = 0; s < per_plane; s++) { f_write(f, strip[s], bytes[s]); mem_free(strip[s]); }
            if (next > end) f_write(f, "", 1);
            pos = next;
        }
    }
    f_close(f);
    mem_free(h.v); mem_free(desc.v); mem_free(off); mem_free(cnt); mem_free(v); mem_free(n);
    replace_file(part, path);
}

/* ============================================================================ the files of an image folder (paths.py) */
static void strs_free(StrList *l) { for (int i = 0; i < l->n; i++) mem_free(l->v[i]); mem_free(l->v); memset(l, 0, sizeof *l); }
static char *channel_file(const char *folder, const char *name) {
    char *file = str_fmt("%s.tif", name), *path = path_join(folder, file);
    mem_free(file);
    return path;
}
/* readers.save_projection: the maximum over z of a stack as projections/<name>_max.tif next to the stack's file.
   The window shows these when an image is opened (much faster than reading the stacks). */
static void projection(const char *stack_file, Arr stack, bool keep) {
    if (!stack.p || stack.d < 1) return;
    char *dir = path_dir(stack_file), *folder = path_join(dir, "projections"), *stem = path_stem(stack_file);
    char *name = str_fmt("%s_max.tif", stem), *path = path_join(folder, name);
    make_dirs(folder);
    Arr m = max_project(stack);
    tiff_save_plain(path, m, false);
    if (keep) tiff_keep_max(stack_file, m);
    arr_free(&m);
    mem_free(dir); mem_free(folder); mem_free(stem); mem_free(name); mem_free(path);
}
void save_projection(const char *stack_file, Arr stack) { projection(stack_file, stack, false); }
/* one channel of readers.save_channel_stacks */
void save_channel_stack(const char *image_folder, const char *name, Arr stack) {
    char *path = channel_file(image_folder, name);
    tiff_save_ome(path, stack, name);
    projection(path, stack, true);                            /* the stack is what was just written to that file */
    log_line("..saving %s channel to %s", name, path);
    mem_free(path);
}
/* Image.max_projection for a stack that is not in memory: always from <channel>.tif, as in Python (the file in
   projections/ is only for showing; nothing checks that it still belongs to the stack). */
Arr channel_projection(const char *image_folder, const char *channel) {
    char *path = channel_file(image_folder, channel);
    if (!file_exists(path)) fail("%s is missing: it is written by step 1 (read) - run that step for this image first", path);
    Arr m = tiff_read_max(path);
    mem_free(path);
    return m;
}

/* ======================================================================== TIFF stacks as input (tiff_input.py)
   An OME-TIFF or an ImageJ / Fiji hyperstack with the fluorescence channels as z-stacks. Which channel is which mRNA:
   the channel names in the file are matched against the config's "channels" ("filter", the key or "mrna"); files
   without names need "tiff_channel" in every entry. The axis order comes from the file; files without it need
   "tiff_axes". The DIC image is a file of its own, or a channel of the stack ("dic_channel": a name or an index). */
static u64 rd(const u8 *p, int bytes, bool be) { u64 v = 0; for (int i = 0; i < bytes; i++) v |= (u64)p[be ? bytes - 1 - i : i] << (8 * i); return v; }
/* the bytes of a tag of the first page; NULL when it is not there */
static u8 *first_page_tag(File *f, i64 size, int wanted, int *type, u64 *count, bool *be) {
    static const int SIZE[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8 };
    u8 h[16];
    if (size < 16) return NULL;
    f_read(f, 0, h, 16);
    *be = h[0] == 'M';
    bool big = rd(h + 2, 2, *be) == 43;
    i64 ifd = (i64)(big ? rd(h + 8, 8, *be) : rd(h + 4, 4, *be));
    int room = big ? 8 : 4, entry = big ? 20 : 12;
    if (ifd < 8 || ifd + 8 > size) return NULL;
    f_read(f, ifd, h, (size_t)(big ? 8 : 2));
    u64 n = rd(h, big ? 8 : 2, *be);
    i64 at = ifd + (big ? 8 : 2);
    if (n > 4096 || at + (i64)n * entry > size) return NULL;
    u8 *e = mem_raw((size_t)n * (size_t)entry + 1), *out = NULL;
    f_read(f, at, e, (size_t)n * (size_t)entry);
    for (u64 i = 0; i < n && !out; i++) {
        const u8 *q = e + i * (u64)entry;
        if ((int)rd(q, 2, *be) != wanted) continue;
        *type = (int)rd(q + 2, 2, *be);
        *count = rd(q + 4, room, *be);
        if (*type > 18 || !SIZE[*type] || *count > (u64)size) break;
        size_t bytes = (size_t)*count * (size_t)SIZE[*type];
        out = mem(bytes + 8);
        if (bytes <= (size_t)room) memcpy(out, q + 4 + room, bytes);
        else {
            i64 where = (i64)rd(q + 4 + room, room, *be);
            if (where < 0 || where + (i64)bytes > size) { mem_free(out); out = NULL; break; }
            f_read(f, where, out, bytes);
        }
    }
    mem_free(e);
    return out;
}
static void utf8_add(Buf *b, unsigned c) {
    u8 o[4]; size_t n;
    if (c < 0x80) { o[0] = (u8)c; n = 1; }
    else if (c < 0x800) { o[0] = (u8)(0xC0 | c >> 6); o[1] = (u8)(0x80 | (c & 63)); n = 2; }
    else if (c < 0x10000) { o[0] = (u8)(0xE0 | c >> 12); o[1] = (u8)(0x80 | (c >> 6 & 63)); o[2] = (u8)(0x80 | (c & 63)); n = 3; }
    else { o[0] = (u8)(0xF0 | c >> 18); o[1] = (u8)(0x80 | (c >> 12 & 63)); o[2] = (u8)(0x80 | (c >> 6 & 63)); o[3] = (u8)(0x80 | (c & 63)); n = 4; }
    buf_add(b, o, n);
}
/* The slice labels ImageJ stores in the tags 50838 (sizes) and 50839 (data), as tifffile's "Labels".
   One label alone is not a list for tifffile, so Python finds no names then; the same here. */
static StrList imagej_labels(const char *path) {
    StrList labels = {0};
    File *f = f_open(path, "r");
    i64 size = f_size(f);
    int t1 = 0, t2 = 0; u64 n1 = 0, n2 = 0; bool be = false;
    u8 *raw_sizes = first_page_tag(f, size, 50838, &t1, &n1, &be), *data = first_page_tag(f, size, 50839, &t2, &n2, &be);
    f_close(f);
    if (raw_sizes && data && t1 == T_LONG && (t2 == 1 || t2 == 7) && n1 >= 1 && n2 >= 12 && (!memcmp(data, "IJIJ", 4) || !memcmp(data, "JIJI", 4))) {
        u64 header = rd(raw_sizes, 4, be);
        if (header >= 12 && header <= 804 && 4 + (header - 4) / 8 * 8 <= n2) {
            u64 kinds = (header - 4) / 8, pos = 4 + kinds * 8, counter = 0;
            for (u64 k = 0; k < kinds; k++) {
                const u8 *kind = data + 4 + k * 8;
                u64 count = rd(kind + 4, 4, be);
                bool is_labels = (!memcmp(kind, "labl", 4) || !memcmp(kind, "lbal", 4)) && count != 1;
                for (u64 i = 0; i < count; i++) {
                    if (++counter >= n1) goto done;
                    u64 bytes = rd(raw_sizes + counter * 4, 4, be);
                    if (pos + bytes > n2) goto done;
                    if (is_labels) {
                        Buf b = {0};
                        buf_add(&b, "", 0);
                        for (u64 q = 0; q + 1 < bytes; q += 2) {
                            unsigned c = (unsigned)rd(data + pos + q, 2, be);
                            if (c >= 0xD800 && c < 0xDC00 && q + 3 < bytes) {
                                unsigned lo = (unsigned)rd(data + pos + q + 2, 2, be);
                                if (lo >= 0xDC00 && lo < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00); q += 2; }
                            }
                            utf8_add(&b, c);
                        }
                        PUSH(labels, b.v);
                    }
                    pos += bytes;
                }
            }
        }
    }
done:
    mem_free(raw_sizes); mem_free(data);
    return labels;
}
static bool word_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
/* re.findall(r'<Channel\b[^>]*\bName="([^"]*)"', xml): the Name of every Channel element */
static StrList ome_channel_names(const char *xml) {
    StrList names = {0};
    for (const char *p = xml; (p = strstr(p, "<Channel"));) {
        p += 8;
        if (word_char(*p)) continue;
        const char *end = p + strcspn(p, ">"), *found = NULL;
        for (const char *q = p; (q = strstr(q, "Name=\"")) && q <= end; q++) if (!word_char(q[-1]) && strchr(q + 6, '"')) found = q;
        if (!found) continue;
        found += 6;
        size_t n = strcspn(found, "\"");
        PUSH(names, str_dupn(found, n));
        p = found + n + 1;
    }
    return names;
}
static void stack_info_or_fail(const char *path, StackInfo *s) {
    TiffInfo t = tiff_info(path);
    const char *desc = t.description ? t.description : "";
    char *trimmed = str_trim(desc);
    s->ome = str_ends(trimmed, "OME>");
    s->imagej = str_starts(desc, "ImageJ=") || str_starts(desc, "SCIFIO=");
    s->type = t.plane0.type; s->planes = t.planes;
    mem_free(trimmed);
    const char *shape = desc[0] == '{' ? strstr(desc, "\"shape\":") : NULL;
    if (t.planes > 1 && (s->ome || s->imagej) && t.axes[0]) {
        s->dims = (int)strlen(t.axes);
        memcpy(s->axes, t.axes, sizeof t.axes);
        memcpy(s->shape, t.shape, sizeof t.shape);
    } else if (t.planes > 1 && shape) {                             /* written by tifffile: {"shape": [3, 41, 512, 512], "axes": "CZYX"} */
        int n = 0;
        i64 pages = 1;
        shape += 8;
        while (*shape == ' ' || *shape == '[') shape++;
        for (char *e; n < 10 && *shape >= '0' && *shape <= '9'; n++) { s->shape[n] = (int)strtol(shape, &e, 10); shape = e; while (*shape == ',' || *shape == ' ') shape++; }
        for (int i = 0; i < n - 2; i++) pages *= s->shape[i];
        if (n >= 3 && *shape == ']' && pages == t.planes && s->shape[n - 2] == t.plane0.h && s->shape[n - 1] == t.plane0.w) {
            s->dims = n;
            const char *a = strstr(desc, "\"axes\": \"");
            if (a && (int)strcspn(a + 9, "\"") == n) memcpy(s->axes, a + 9, (size_t)n);
            else { memset(s->axes, 'Q', (size_t)n - 2); s->axes[n - 2] = 'Y'; s->axes[n - 1] = 'X'; }
        }
    }
    if (!s->dims) {                                                 /* pages without a description of how they belong together */
        s->dims = t.planes > 1 ? 3 : 2;
        int k = 0;
        if (t.planes > 1) { s->axes[k] = 'I'; s->shape[k++] = t.planes; }
        s->axes[k] = 'Y'; s->shape[k++] = t.plane0.h; s->axes[k] = 'X'; s->shape[k] = t.plane0.w;
    }
    int n_channels = 1;
    for (int i = 0; i < s->dims; i++) if (s->axes[i] == 'C') { n_channels = s->shape[i]; break; }
    StrList names = {0};
    if (s->ome) names = ome_channel_names(desc);
    else if (s->imagej) {
        names = imagej_labels(path);
        if (names.n >= n_channels) while (names.n > n_channels) mem_free(names.v[--names.n]);
    }
    if (names.n != n_channels) strs_free(&names);
    s->channel_names = names;
    for (int i = 0; i < t.channels.n; i++) mem_free(t.channels.v[i]);
    mem_free(t.channels.v); mem_free(t.description);
}
/* tiff_input.is_stack: the axes, shape and channel names of a TIFF with several planes. false for a 2D image
   (the DIC file), for other file types and for a file that cannot be read (the reason goes to the log). */
bool stack_info(const char *path, StackInfo *info) {
    memset(info, 0, sizeof *info);
    if (!str_endsi(path, ".tif") && !str_endsi(path, ".tiff")) return false;
    Guard g;
    if (TRY(&g)) { stack_info_or_fail(path, info); guard_ok(&g); }
    else { log_line("%s: not readable as a TIFF stack (%s)", path_name(path), g.message); memset(info, 0, sizeof *info); return false; }
    return info->dims >= 3;
}

/* where the planes of a channel are in the file: plane (c, z) is page c * nz + z (c_outer) or z * nc + c */
typedef struct { int nc, nz; bool c_outer; } Layout;
static int page_of(Layout l, int c, int z) { return l.c_outer ? c * l.nz + z : z * l.nc + c; }
static char *shape_text(const int *shape, int n) {
    Buf b = {0};
    buf_str(&b, "(");
    for (int i = 0; i < n; i++) buf_fmt(&b, "%s%d", i ? ", " : "", shape[i]);
    buf_str(&b, ")");
    return b.v;
}
/* tiff_input._to_czyx: other axes than C, Z, Y, X must have size 1 */
static Layout stack_layout(const char *name, const StackInfo *info, const char *given) {
    char axes[16] = {0};
    int shape[10], n = info->dims;
    if (given && *given) {
        if ((int)strlen(given) != n) {
            char *s = shape_text(info->shape, n);
            fail("%s: \"tiff_axes\" is \"%s\" (%d axes) but the file has %d: %s, read as %s", name, given, (int)strlen(given), n, s, info->axes);
        }
        for (int i = 0; i < n; i++) axes[i] = given[i] >= 'a' && given[i] <= 'z' ? (char)(given[i] - 32) : given[i];
    } else {
        if (!strpbrk(info->axes, "CZ")) fail("%s: no axis information in the file - set \"tiff_axes\" (e.g. \"ZCYX\") in the config's parameters", name);
        memcpy(axes, info->axes, (size_t)n);
    }
    memcpy(shape, info->shape, sizeof shape);
    for (int i = 0; i < n;) {
        if (strchr("CZYX", axes[i])) { i++; continue; }
        int first = (int)(strchr(axes, axes[i]) - axes);            /* Python looks at the first axis with this letter */
        if (shape[first] != 1) fail("%s: cannot handle axis '%c' of size %d (axes %s)", name, axes[first], shape[first], axes);
        memmove(axes + first, axes + first + 1, (size_t)(n - first)); memmove(shape + first, shape + first + 1, sizeof(int) * (size_t)(n - first - 1));
        n--; i = 0;
    }
    for (const char *p = "CZYX"; *p; p++) {
        const char *a = strchr(axes, *p);
        if (a && strchr(a + 1, *p)) fail("%s: axis '%c' is there twice (axes %s)", name, *p, axes);
        if (!a && (*p == 'Y' || *p == 'X')) fail("%s: the axes %s have no '%c'", name, axes, *p);
    }
    if (n < 2 || axes[n - 2] != 'Y' || axes[n - 1] != 'X')
        fail("%s: the axes are %s; buddy desktop reads stacks whose planes are stored whole, that is with Y and X last (e.g. \"ZCYX\")", name, axes);
    Layout l = { 1, 1, false };
    for (int i = 0; i < n - 2; i++) {
        if (axes[i] == 'C') { l.nc = shape[i]; l.c_outer = i == 0; }
        else l.nz = shape[i];
    }
    return l;
}
static void py_list(Buf *b, const StrList *names, const int *numbers, int n) {    /* as Python prints a list */
    buf_str(b, "[");
    for (int i = 0; i < n; i++) { if (names) buf_fmt(b, "%s'%s'", i ? ", " : "", names->v[numbers ? numbers[i] : i]); else buf_fmt(b, "%s%d", i ? ", " : "", numbers[i]); }
    buf_str(b, "]");
}
static bool is_entry(const Json *channels, int i) { return channels->keys[i][0] != '_' && channels->v[i] && channels->v[i]->type == J_DICT; }
static const char *entry_text(const Json *entry, const char *key, const char *fallback) {
    const Json *j = json_get(entry, key);
    return j && j->type == J_STR ? j->str : fallback;
}

/* the channels step 1 writes: name (the "mrna" of the config entry), where it is in the file */
typedef struct { char *name, *source; int index; } Pick;
typedef struct { Pick *v; int n, cap; } Picks;
/* Python keeps the channels in a dict: a name that comes twice keeps its first place and gets the later channel */
static void pick_add(Picks *p, const char *name, char *source, int index) {
    for (int i = 0; i < p->n; i++) if (str_eq(p->v[i].name, name)) { mem_free(p->v[i].source); p->v[i].source = source; p->v[i].index = index; return; }
    Pick k = { str_dup(name), source, index };
    PUSH(*p, k);
}
static bool all_digits(const char *s) { if (!*s) return false; for (; *s; s++) if (*s < '0' || *s > '9') return false; return true; }

/* tiff_input.read_stack up to the reading: which page is what. *dic: the channel with the DIC image, or -1. */
static Picks stack_picks(const char *path, const Json *channels, const Json *parameters, Layout *layout, int *dic) {
    const char *name = path_name(path);
    StackInfo info;
    if (!stack_info(path, &info)) fail("%s is not a TIFF stack", path);
    const char *given = entry_text(parameters, "tiff_axes", "");
    *layout = stack_layout(name, &info, given);
    int n_channels = layout->nc;
    const StrList *names = &info.channel_names;
    const Json *d = json_get(parameters, "dic_channel");
    char *dic_name = d && d->type == J_NUM ? str_fmt(d->is_int ? "%.0f" : "%g", d->num) : str_dup(entry_text(parameters, "dic_channel", "DIC"));
    Picks picks = {0};
    bool *used = NEW(bool, n_channels + 1);
    for (int i = 0; i < channels->n; i++) {
        if (!is_entry(channels, i)) continue;
        const char *key = channels->keys[i];
        const Json *cfg = channels->v[i], *tc = json_get(cfg, "tiff_channel");
        long idx = -1;
        bool have = false;
        if (!json_is_null(tc)) {
            char *end = NULL;
            if (tc->type == J_NUM) { idx = (long)tc->num; have = true; }
            else if (tc->type == J_STR) { idx = strtol(tc->str, &end, 10); have = end != tc->str && !*end; }
            if (!have) fail("%s: \"tiff_channel\" of '%s' must be a whole number (the channel's index in the file, counted from 0)", name, key);
        } else if (names->n) {
            char *filter = str_trim(entry_text(cfg, "filter", ""));
            const char *mrna = entry_text(cfg, "mrna", "");
            for (int k = 0; k < names->n && !have; k++) {
                char *nm = str_trim(names->v[k]);
                if (*nm && (str_eq(nm, filter) || str_eq(nm, key) || str_eq(nm, mrna))) { idx = k; have = true; }
                mem_free(nm);
            }
            mem_free(filter);
        }
        if (!have) {
            Buf b = {0};
            if (names->n) py_list(&b, names, NULL, names->n); else buf_str(&b, "missing");
            fail("%s: cannot tell which channel is '%s': the file's channel names are %s; add \"tiff_channel\": <index> to that entry of \"channels\" in the config", name, key, b.v);
        }
        if (idx < 0 || idx >= n_channels) fail("%s: \"tiff_channel\" %ld for '%s' but the file has %d channels", name, idx, key, n_channels);
        used[idx] = true;
        const char *mrna = entry_text(cfg, "mrna", key);
        pick_add(&picks, mrna, names->n ? str_fmt("channel %ld (%s)", idx, names->v[idx]) : str_fmt("channel %ld (no name)", idx), (int)idx);
        log_line("......channel %ld (%s) -> %s, shape (%d, %d, %d)", idx, names->n ? names->v[idx] : "no name", mrna, layout->nz, info.shape[info.dims - 2], info.shape[info.dims - 1]);
    }
    *dic = -1;
    for (int k = 0; k < names->n && *dic < 0; k++) {
        char *nm = str_trim(names->v[k]);
        if (str_eqi(nm, dic_name)) *dic = k;
        mem_free(nm);
    }
    if (*dic < 0 && all_digits(dic_name)) {
        *dic = atoi(dic_name);
        if (*dic >= n_channels) fail("%s: \"dic_channel\" is %s but the file has %d channels (counted from 0)", name, dic_name, n_channels);
    }
    if (*dic >= 0 && used[*dic]) *dic = -1;                         /* a fluorescence channel of the config */
    if (*dic >= 0) log_line("......channel %d -> DIC (middle z plane)", *dic);
    int unused[64], n_unused = 0;
    for (int i = 0; i < n_channels && n_unused < 64; i++) if (!used[i] && i != *dic) unused[n_unused++] = i;
    if (n_unused) {
        Buf b = {0};
        py_list(&b, names->n ? names : NULL, unused, n_unused);
        log_line("......ignoring channel(s) %s (not a 'filter' in the config)", b.v);
        mem_free(b.v);
    }
    mem_free(used); mem_free(dic_name);
    strs_free(&info.channel_names);
    return picks;
}

/* ============================================================================================================ step 1 */
static void result_add(ReadResult *r, const Pick *p, Arr a) {
    if (!r->channels.n) { r->type = a.type; r->planes = a.d; r->height = a.h; r->width = a.w; }
    PUSH(r->channels, str_dup(p->name));
    PUSH(r->sources, str_dup(p->source));
}
void read_result_free(ReadResult *r) { strs_free(&r->channels); strs_free(&r->sources); memset(r, 0, sizeof *r); }

/* pipeline.read_image without img.json: Image.read_image, read_cells and save_input_layers. Python holds all channels
   in memory and then writes them; here one channel at a time is read, written and let go, and what can be wrong
   (channels, DIC image) is looked at before the first file is written. */
ReadResult read_step(const char *image_file, const char *dic_file, const char *image_folder, const Json *channels, const Json *parameters) {
    ReadResult r = {0};
    double tic = now();
    if (!channels || channels->type != J_DICT) fail("the config has no \"channels\" block");
    if (!file_exists(image_file)) fail("%s is missing", image_file);
    bool tiff = str_endsi(image_file, ".tif") || str_endsi(image_file, ".tiff");
    if (!tiff && !str_endsi(image_file, ".vsi")) fail("%s: buddy desktop reads Olympus .vsi images and TIFF stacks (.tif, .tiff)", path_name(image_file));
    if (dic_file && !*dic_file) dic_file = NULL;
    Picks picks = {0};
    Layout layout = { 1, 1, false };
    int dic_channel = -1;
    Vsi *vsi = NULL;
    if (tiff) {
        log_line("reading fluorescence image (TIFF stack): %s", image_file);
        picks = stack_picks(image_file, channels, parameters, &layout, &dic_channel);
    } else {
        log_line("reading fluorescence image: %s", image_file);
        vsi = vsi_open(image_file);
        StrList filters = vsi_channels(vsi);                        /* "CY5, CY3.5 NAR, CY3, DAPI" -> the filter names in channel order */
        log_line("....reading series '%s'", vsi_series(vsi));
        for (int c = 0; c < filters.n; c++) {
            const Json *found = NULL;                               /* filter2mRNA: the last entry with this filter */
            for (int k = 0; k < channels->n; k++) if (is_entry(channels, k) && str_eq(entry_text(channels->v[k], "filter", NULL), filters.v[c])) found = channels->v[k];
            if (!found) { log_line("......ignoring unknown channel token '%s' (not a 'filter' in the config)", filters.v[c]); continue; }
            const char *mrna = entry_text(found, "mrna", NULL);
            if (!mrna) for (int k = 0; k < channels->n; k++) if (channels->v[k] == found) mrna = channels->keys[k];
            log_line("......reading in channel: C=%d filter=%s mrna=%s", c, filters.v[c], mrna);
            pick_add(&picks, mrna, str_dup(filters.v[c]), c);
        }
        if (!picks.n) fail("%s: none of its channels (%s) is a \"filter\" of the config's \"channels\"", path_name(image_file), vsi_series(vsi));
    }
    /* the DIC image: its own file, or the DIC channel of the stack (middle z plane) */
    Arr dic;
    if (!dic_file && dic_channel >= 0) {
        log_line("cell image: the DIC channel of the TIFF stack");
        dic = tiff_read_range(image_file, page_of(layout, dic_channel, layout.nz > 1 ? layout.nz / 2 : 0), 1, 1);
        r.dic_from_stack = true;
    } else if (dic_file) {
        log_line("reading cell image: %s", dic_file);
        if (!file_exists(dic_file)) fail("the DIC image %s is missing", dic_file);
        dic = tiff_read(dic_file);
    } else if (tiff) fail("%s: no DIC image - it is expected as a file <name>_DIC.tif next to the stack, or as a channel of the stack "
                          "(a channel named \"DIC\", or \"dic_channel\" in the config's \"tiff_input\")", path_name(image_file));
    else fail("%s: no DIC image - it is expected as a file <name>_DIC.tif next to the .vsi file", path_name(image_file));
    r.dic_type = dic.type; r.dic_planes = dic.d; r.dic_height = dic.h; r.dic_width = dic.w;

    make_dirs(image_folder);
    log_line("saving layers to: %s", image_folder);
    for (int i = 0; i < picks.n; i++) {
        check_cancel();
        Pick *p = &picks.v[i];
        double t0 = now();
        Arr a = vsi ? vsi_read(vsi, p->index) : tiff_read_range(image_file, page_of(layout, p->index, 0), layout.nz, layout.c_outer ? 1 : layout.nc);
        double t1 = now();
        save_channel_stack(image_folder, p->name, a);
        log_line("....%s: read in %.2f s, saved in %.2f s", p->name, t1 - t0, now() - t1);
        result_add(&r, p, a);
        arr_free(&a);
    }
    if (vsi) vsi_close(vsi);
    char *path = path_join(image_folder, "DIC.tif");
    tiff_save_plain(path, dic, dic.d > 1);
    log_line("..saving DIC channel to %s", path);
    mem_free(path);
    arr_free(&dic);
    for (int i = 0; i < picks.n; i++) { mem_free(picks.v[i].name); mem_free(picks.v[i].source); }
    mem_free(picks.v);
    r.seconds = now() - tic;
    return r;
}

StackRead read_stack_memory(const char *image_file, const Json *channels, const Json *parameters) {
    StackRead r = {0};
    if (!channels || channels->type != J_DICT) fail("the config has no \"channels\" block");
    Layout layout = { 1, 1, false };
    int dic_channel = -1;
    log_line("reading fluorescence image (TIFF stack): %s", image_file);
    Picks picks = stack_picks(image_file, channels, parameters, &layout, &dic_channel);
    r.stacks = NEW(Arr, picks.n + 1);
    for (int i = 0; i < picks.n; i++) {
        check_cancel();
        Pick *p = &picks.v[i];
        r.stacks[i] = tiff_read_range(image_file, page_of(layout, p->index, 0), layout.nz, layout.c_outer ? 1 : layout.nc);
        PUSH(r.names, str_dup(p->name));
        mem_free(p->name); mem_free(p->source);
    }
    mem_free(picks.v);
    if (dic_channel >= 0) r.dic = tiff_read_range(image_file, page_of(layout, dic_channel, layout.nz > 1 ? layout.nz / 2 : 0), 1, 1);
    return r;
}

Json *read_results(const ReadResult *r, const Json *channels) {
    Json *results = json_dict(), *settings = json_dict(), *read = json_dict(), *filters = json_dict();
    for (int i = 0; i < r->channels.n; i++) if (!str_eq(r->channels.v[i], "DAPI")) json_set(results, r->channels.v[i], json_dict());
    for (int i = 0; channels && i < channels->n; i++) if (is_entry(channels, i)) {
        const Json *f = json_get(channels->v[i], "filter");
        json_set(filters, channels->keys[i], f ? json_copy(f) : json_null());
    }
    json_set(read, "channels", filters);
    json_set(settings, "read", read);
    json_set(results, "settings", settings);
    return results;
}
