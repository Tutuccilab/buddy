#include <stdio.h>
#include <math.h>
#include "deflate.h"

/* ---- reading ---- */
typedef struct { const u8 *p, *end; u64 bits; int n; } BitIn;
static inline void refill(BitIn *b) { while (b->n <= 56) { if (b->p < b->end) b->bits |= (u64)*b->p << b->n; b->p++; b->n += 8; } }
static inline unsigned take(BitIn *b, int k) { unsigned v = (unsigned)(b->bits & (((u64)1 << k) - 1)); b->bits >>= k; b->n -= k; return v; }

#define FAST 10
typedef struct { u16 fast[1 << FAST]; u16 count[16], symbol[288]; } Huff;       /* fast: symbol << 4 | length */
static unsigned reverse(unsigned c, int n) { unsigned r = 0; while (n--) { r = r << 1 | (c & 1); c >>= 1; } return r; }
static void huff_make(Huff *h, const u8 *len, int n) {
    memset(h, 0, sizeof *h);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    u16 offs[16] = {0}, code[16] = {0};
    int left = 1;
    for (int i = 1; i < 16; i++) { left = left * 2 - h->count[i]; if (left < 0) fail("damaged compressed data"); }
    for (int i = 1; i < 16; i++) { offs[i] = (u16)(offs[i - 1] + h->count[i - 1]); code[i] = (u16)((code[i - 1] + h->count[i - 1]) << 1); }
    for (int i = 0; i < n; i++) if (len[i]) {
        h->symbol[offs[len[i]]++] = (u16)i;
        unsigned c = code[len[i]]++;
        if (len[i] <= FAST) for (unsigned r = reverse(c, len[i]); r < 1 << FAST; r += 1u << len[i]) h->fast[r] = (u16)(i << 4 | len[i]);
    }
}
static inline int huff_get(BitIn *b, const Huff *h) {
    unsigned f = h->fast[b->bits & ((1 << FAST) - 1)];
    if (f) { take(b, f & 15); return (int)(f >> 4); }
    int code = 0, first = 0, index = 0;
    for (int k = 1; k < 16; k++) {
        code |= (int)take(b, 1);
        int c = h->count[k];
        if (code - c < first) return h->symbol[index + code - first];
        index += c; first = (first + c) << 1; code <<= 1;
    }
    fail("damaged compressed data");
}
static const u16 LBASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const u8 LEXTRA[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const u16 DBASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const u8 DEXTRA[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
static const u8 ORDER[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

size_t inflate_to(const u8 *in, size_t n, u8 *out, size_t cap, bool zlib_header) {
    BitIn b = { in + (zlib_header ? 2 : 0), in + n, 0, 0 };
    size_t o = 0;
    Huff *lit = NEW_RAW(Huff, 2), *dist = lit + 1;
    for (int last = 0; !last;) {
        refill(&b);
        if (b.p > b.end + 16) fail("damaged compressed data");
        last = (int)take(&b, 1);
        int type = (int)take(&b, 2);
        if (type == 0) {
            take(&b, b.n & 7);
            refill(&b);
            size_t k = take(&b, 16); take(&b, 16);
            const u8 *src = b.p - b.n / 8;
            if (src + k > b.end) fail("damaged compressed data");
            size_t w = MIN(k, cap - o);
            memcpy(out + o, src, w); o += w;
            b.p = src + k; b.bits = 0; b.n = 0;
            if (w < k) break;
            continue;
        }
        if (type == 3) fail("damaged compressed data");
        u8 len[320] = {0};
        if (type == 1) {
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            huff_make(lit, len, 288);
            for (int i = 0; i < 30; i++) len[i] = 5;
            huff_make(dist, len, 30);
        } else {
            int nl = (int)take(&b, 5) + 257, nd = (int)take(&b, 5) + 1, nc = (int)take(&b, 4) + 4;
            refill(&b);
            for (int i = 0; i < nc; i++) { if (b.n < 3) refill(&b); len[ORDER[i]] = (u8)take(&b, 3); }
            huff_make(lit, len, 19);
            memset(len, 0, sizeof len);
            for (int i = 0; i < nl + nd;) {
                refill(&b);
                int s = huff_get(&b, lit);
                if (s < 16) { len[i++] = (u8)s; continue; }
                int rep = s == 16 ? 3 + (int)take(&b, 2) : s == 17 ? 3 + (int)take(&b, 3) : 11 + (int)take(&b, 7);
                u8 v = s == 16 && i ? len[i - 1] : 0;
                if (i + rep > nl + nd) fail("damaged compressed data");
                while (rep--) len[i++] = v;
            }
            u8 dl[32] = {0};
            memcpy(dl, len + nl, (size_t)MIN(nd, 32));
            huff_make(dist, dl, 30);
            huff_make(lit, len, nl);
        }
        for (;;) {
            refill(&b);
            int s = huff_get(&b, lit);
            if (s < 256) { if (o >= cap) goto done; out[o++] = (u8)s; continue; }
            if (s == 256) break;
            if (s > 285 || b.p > b.end + 16) fail("damaged compressed data");
            size_t l = LBASE[s - 257] + take(&b, LEXTRA[s - 257]);
            refill(&b);
            int d = huff_get(&b, dist);
            if (d > 29) fail("damaged compressed data");
            size_t back = DBASE[d] + take(&b, DEXTRA[d]);
            if (back > o) fail("damaged compressed data");
            l = MIN(l, cap - o);
            if (back >= l) memcpy(out + o, out + o - back, l);
            else for (size_t i = 0; i < l; i++) out[o + i] = out[o + i - back];
            o += l;
        }
    }
done:
    mem_free(lit);
    return o;
}

/* ---- writing: greedy matching with one candidate per hash, dynamic Huffman codes per block ---- */
typedef struct { u8 *v; size_t n, cap; u64 bits; int k; } BitOut;
static inline void put(BitOut *b, unsigned v, int n) {
    b->bits |= (u64)v << b->k; b->k += n;
    while (b->k >= 8) {
        if (b->n + 8 > b->cap) { size_t c = b->cap * 2 + 64; b->v = mem_grow(b->v, b->n, c); b->cap = c; }
        b->v[b->n++] = (u8)b->bits; b->bits >>= 8; b->k -= 8;
    }
}
/* code lengths (at most `limit` bits) from symbol counts: Huffman's algorithm, with the counts flattened until it fits */
static void code_lengths(const u32 *count, int n, int limit, u8 *len) {
    u32 c[288];
    memcpy(c, count, sizeof(u32) * (size_t)n);
    for (;;) {
        struct { u32 w; int sym; } leaf[288];
        int m = 0, parent[576], used = 0;
        for (int i = 0; i < n; i++) { len[i] = 0; if (c[i]) { int j = m++; while (j && leaf[j - 1].w > c[i]) { leaf[j] = leaf[j - 1]; j--; } leaf[j].w = c[i]; leaf[j].sym = i; } }
        if (m == 0) return;
        if (m == 1) { len[leaf[0].sym] = 1; return; }
        u32 inner[288]; int i = 0, j = 0;
        for (used = 0; used < m - 1; used++) {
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
static void codes_of(const u8 *len, int n, u16 *code) {
    int count[16] = {0}, next[16] = {0};
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (int i = 1; i < 16; i++) next[i] = (next[i - 1] + count[i - 1]) << 1;
    for (int i = 0; i < n; i++) if (len[i]) code[i] = (u16)reverse((unsigned)next[len[i]]++, len[i]);
}
u8 *zlib_compress(const u8 *in, size_t n, size_t *out_n) {
    enum { HB = 15, BLOCK = 1 << 16 };
    BitOut b = { NEW_RAW(u8, n / 2 + 1024), 0, n / 2 + 1024, 0, 0 };
    i32 *head = NEW_RAW(i32, 1 << HB);
    for (int i = 0; i < 1 << HB; i++) head[i] = -1;
    u32 *sym = NEW_RAW(u32, BLOCK);
    u8 lsym[259], dsym_small[512];
    for (int i = 0; i < 29; i++) for (int l = LBASE[i]; l < (i < 28 ? LBASE[i + 1] : 259); l++) lsym[l] = (u8)i;
    lsym[258] = 28;
    for (int d = 1; d <= 512; d++) { int i = 0; while (i < 29 && DBASE[i + 1] <= d) i++; dsym_small[d - 1] = (u8)i; }
    put(&b, 0x78, 8); put(&b, 0x01, 8);
    size_t pos = 0;
    do {
        u32 cl[288] = {0}, cd[30] = {0};
        int m = 0;
        while (pos < n && m < BLOCK) {
            size_t l = 0; i32 from = 0;
            if (pos + 4 <= n) {
                u32 w; memcpy(&w, in + pos, 4);
                u32 h = w * 2654435761u >> (32 - HB);
                from = head[h]; head[h] = (i32)pos;
                if (from >= 0 && pos - (size_t)from <= 32768 && !memcmp(in + from, in + pos, 4)) {
                    l = 4;
                    size_t most = MIN(n - pos, 258);
                    while (l < most && in[(size_t)from + l] == in[pos + l]) l++;
                }
            }
            if (l) {
                unsigned d = (unsigned)(pos - (size_t)from);
                int ds; if (d <= 512) ds = dsym_small[d - 1]; else { ds = 18; while (ds < 29 && DBASE[ds + 1] <= d) ds++; }
                cl[257 + lsym[l]]++; cd[ds]++;
                sym[m++] = 1u << 31 | (u32)l << 16 | d % 32768;
                pos += l;
            } else { cl[in[pos]]++; sym[m++] = in[pos++]; }
        }
        cl[256] = 1;
        u8 len[288 + 30] = {0}; u16 code[288] = {0}, dcode[30] = {0};
        code_lengths(cl, 286, 15, len);
        int nl = 286; while (nl > 257 && !len[nl - 1]) nl--;
        code_lengths(cd, 30, 15, len + nl);
        int nd = 30; while (nd > 1 && !len[nl + nd - 1]) nd--;
        codes_of(len, nl, code); codes_of(len + nl, nd, dcode);
        struct { u8 s, extra, bits; } rle[320]; int nr = 0;
        u32 cc[19] = {0};
        for (int i = 0; i < nl + nd;) {
            int run = 1;
            while (i + run < nl + nd && len[i + run] == len[i]) run++;
            if (!len[i] && run >= 3) { run = MIN(run, 138); if (run < 11) { rle[nr].s = 17; rle[nr].extra = (u8)(run - 3); rle[nr].bits = 3; } else { rle[nr].s = 18; rle[nr].extra = (u8)(run - 11); rle[nr].bits = 7; } }
            else if (i && len[i] == len[i - 1] && run >= 3) { run = MIN(run, 6); rle[nr].s = 16; rle[nr].extra = (u8)(run - 3); rle[nr].bits = 2; }
            else { run = 1; rle[nr].s = len[i]; rle[nr].extra = 0; rle[nr].bits = 0; }
            cc[rle[nr++].s]++;
            i += run;
        }
        u8 clen[19] = {0}; u16 ccode[19] = {0};
        code_lengths(cc, 19, 7, clen); codes_of(clen, 19, ccode);
        int nc = 19; while (nc > 4 && !clen[ORDER[nc - 1]]) nc--;
        put(&b, pos >= n, 1); put(&b, 2, 2); put(&b, (unsigned)nl - 257, 5); put(&b, (unsigned)nd - 1, 5); put(&b, (unsigned)nc - 4, 4);
        for (int i = 0; i < nc; i++) put(&b, clen[ORDER[i]], 3);
        for (int i = 0; i < nr; i++) { put(&b, ccode[rle[i].s], clen[rle[i].s]); if (rle[i].bits) put(&b, rle[i].extra, rle[i].bits); }
        for (int i = 0; i < m; i++) {
            if (!(sym[i] >> 31)) { put(&b, code[sym[i]], len[sym[i]]); continue; }
            unsigned l = sym[i] >> 16 & 511, d = sym[i] & 32767; if (!d) d = 32768;
            int ls = lsym[l], ds; if (d <= 512) ds = dsym_small[d - 1]; else { ds = 18; while (ds < 29 && DBASE[ds + 1] <= d) ds++; }
            put(&b, code[257 + ls], len[257 + ls]); if (LEXTRA[ls]) put(&b, l - LBASE[ls], LEXTRA[ls]);
            put(&b, dcode[ds], len[nl + ds]); if (DEXTRA[ds]) put(&b, d - DBASE[ds], DEXTRA[ds]);
        }
        put(&b, code[256], len[256]);
    } while (pos < n);
    if (b.k) put(&b, 0, 8 - b.k);
    u32 s1 = 1, s2 = 0;
    for (size_t i = 0; i < n;) { size_t e = MIN(i + 5552, n); for (; i < e; i++) { s1 += in[i]; s2 += s1; } s1 %= 65521; s2 %= 65521; }
    put(&b, s2 >> 8, 8); put(&b, s2 & 255, 8); put(&b, s1 >> 8, 8); put(&b, s1 & 255, 8);
    mem_free(head); mem_free(sym);
    *out_n = b.n;
    return b.v;
}

/* ---- MD5 ---- */
static void md5_block(u32 s[4], const u8 *p) {
    static const u8 R[16] = { 7,12,17,22, 5,9,14,20, 4,11,16,23, 6,10,15,21 };
    static u32 K[64];
    if (!K[63]) for (int i = 0; i < 64; i++) K[i] = (u32)(i64)(fabs(sin(i + 1.0)) * 4294967296.0);
    u32 w[16], a = s[0], b = s[1], c = s[2], d = s[3];
    memcpy(w, p, 64);
    for (int i = 0; i < 64; i++) {
        u32 f; int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = 7 * i & 15; }
        u32 t = d; d = c; c = b;
        f += a + K[i] + w[g];
        int r = R[i / 16 * 4 + i % 4];
        b += f << r | f >> (32 - r);
        a = t;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}
void md5_hex(const void *data, size_t n, char out[33]) {
    u32 s[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    const u8 *p = data;
    size_t left = n;
    for (; left >= 64; left -= 64, p += 64) md5_block(s, p);
    u8 t[128] = {0};
    memcpy(t, p, left); t[left] = 0x80;
    size_t k = left < 56 ? 64 : 128;
    u64 bits = (u64)n * 8;
    memcpy(t + k - 8, &bits, 8);
    for (size_t i = 0; i < k; i += 64) md5_block(s, t + i);
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", ((u8 *)s)[i]);
}
