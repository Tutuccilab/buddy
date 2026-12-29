/* glint.c - see glint.h. The 3 x 3 x 3 convolutions are done as 2D Winograd convolutions (the inner loops of nn.c) in
   which the three planes count as three times as many input channels. One tile per processor core. */
#include <immintrin.h>
#include <math.h>
#include <stdlib.h>
#include "cuda.h"
#include "glint.h"
#include "imgproc.h"
#include "nn.h"
#include "weights.h"

enum { TILE = 128, OVERLAP = 16, STEP = TILE - 2 * OVERLAP };
#define GAIN 0.246f                         /* photo-electrons per camera count, and the camera's offset: the network's training data */
#define OFFSET 90.0f
#define UP(x, m) (((x) + (m) - 1) / (m) * (m))

/* ================================================================================================= the network */
typedef struct { int ci, co; float *w, *b, *packed; } Conv;                     /* w[co][ci][3][3][3] */
struct Glint { const NnKernels *k; int width; Conv down[2][2], mid[2], up[2][2]; float *head_w, head_b; Net *net; int card; };     /* net: the same for the graphics card; card: 0 not tested, 1 good, -1 not used */

static float *weights_vec(Weights *w, const char *base, const char *name, size_t n) {
    char *s = str_fmt("%s%s", base, name);
    Tensor *t = weights_get(w, s);
    if (t->n != n) fail("%s: %s has %d values, expected %d", w->path, s, (int)t->n, (int)n);
    float *v = NEW_RAW(float, n);
    memcpy(v, t->v, n * sizeof(float));
    mem_free(s);
    return v;
}
/* a convolution with the batch norm behind it folded in, prepared for Winograd: [36][panel][3 planes x ci][NR = one vector] */
static Conv conv_load(const NnKernels *K, Weights *w, const char *block, int at, int ci, int co) {
    char *c = str_fmt("%s.%d", block, at), *n = str_fmt("%s.%d", block, at + 1), *name = str_fmt("%s.weight", c);
    Tensor *t = weights_get(w, name);
    if (t->ndim != 5 || t->shape[0] != co || t->shape[1] != ci || t->shape[2] != 3 || t->shape[3] != 3 || t->shape[4] != 3)
        fail("%s: this is not a Glint network (%s has another shape)", w->path, name);
    Conv o = { ci, co, weights_vec(w, c, ".weight", (size_t)co * (size_t)ci * 27), weights_vec(w, c, ".bias", (size_t)co), NULL };
    float *g = weights_vec(w, n, ".weight", (size_t)co), *be = weights_vec(w, n, ".bias", (size_t)co);
    float *m = weights_vec(w, n, ".running_mean", (size_t)co), *v = weights_vec(w, n, ".running_var", (size_t)co);
    for (int i = 0; i < co; i++) {
        double s = g[i] / sqrt((double)v[i] + 1e-5);
        for (int k = 0; k < ci * 27; k++) o.w[(size_t)i * (size_t)ci * 27 + (size_t)k] = (float)(o.w[(size_t)i * (size_t)ci * 27 + (size_t)k] * s);
        o.b[i] = (float)((o.b[i] - m[i]) * s + be[i]);
    }
    mem_free(g); mem_free(be); mem_free(m); mem_free(v); mem_free(c); mem_free(n); mem_free(name);
    static const double G[6][3] = { {.25,0,0}, {-1./6,-1./6,-1./6}, {-1./6,1./6,-1./6}, {1./24,1./12,1./6}, {1./24,-1./12,1./6}, {0,0,1} };
    int NR = K->vl, panels = UP(co, NR) / NR;
    o.packed = mem((size_t)36 * (size_t)panels * 3 * (size_t)ci * (size_t)NR * sizeof(float));
    for (int b = 0; b < co; b++) for (int a = 0; a < ci; a++) for (int z = 0; z < 3; z++) {
        const float *k = o.w + ((size_t)b * (size_t)ci + (size_t)a) * 27 + z * 9;
        double q[6][3];
        for (int r = 0; r < 6; r++) for (int x = 0; x < 3; x++) { q[r][x] = 0; for (int y = 0; y < 3; y++) q[r][x] += G[r][y] * k[y * 3 + x]; }
        for (int r = 0; r < 6; r++) for (int s = 0; s < 6; s++) {
            double u = 0;
            for (int x = 0; x < 3; x++) u += q[r][x] * G[s][x];
            o.packed[(((size_t)(r * 6 + s) * (size_t)panels + (size_t)(b / NR)) * 3 * (size_t)ci + (size_t)(z * ci + a)) * (size_t)NR + (size_t)(b % NR)] = (float)u;
        }
    }
    return o;
}
static void conv_free(Conv *c) { mem_free(c->w); mem_free(c->b); mem_free(c->packed); }
Glint *glint_load(const char *path) {
    Weights *w = weights_load(path);
    if (!weights_has(w, "down.0.0.weight") || !weights_has(w, "up.1.3.weight")) fail("%s is not a Glint network", path);
    Glint *g = NEW(Glint, 1);
    const NnKernels *K = g->k = nn_kernels();
    int a = g->width = weights_get(w, "down.0.0.weight")->shape[0];
    g->down[0][0] = conv_load(K, w, "down.0", 0, 2, a);         g->down[0][1] = conv_load(K, w, "down.0", 3, a, a);
    g->down[1][0] = conv_load(K, w, "down.1", 0, a, 2 * a);     g->down[1][1] = conv_load(K, w, "down.1", 3, 2 * a, 2 * a);
    g->mid[0] = conv_load(K, w, "mid", 0, 2 * a, 4 * a);        g->mid[1] = conv_load(K, w, "mid", 3, 4 * a, 4 * a);
    g->up[0][0] = conv_load(K, w, "up.0", 0, 6 * a, 2 * a);     g->up[0][1] = conv_load(K, w, "up.0", 3, 2 * a, 2 * a);
    g->up[1][0] = conv_load(K, w, "up.1", 0, 3 * a, a);         g->up[1][1] = conv_load(K, w, "up.1", 3, a, a);
    g->head_w = weights_vec(w, "head", ".weight", (size_t)a);
    float *b = weights_vec(w, "head", ".bias", 1);
    g->head_b = b[0];
    mem_free(b);
    weights_free(w);
    return g;
}
void glint_free(Glint *g) {
    if (!g) return;
    for (int i = 0; i < 2; i++) { conv_free(&g->mid[i]); for (int k = 0; k < 2; k++) { conv_free(&g->down[i][k]); conv_free(&g->up[i][k]); } }
    mem_free(g->head_w);
    net_free(g->net);
    mem_free(g);
}

typedef struct { float *v; int d, h, w, c; } Vol;                                /* d x h x w x channels */
static size_t vol_size(Vol a) { return (size_t)a.d * (size_t)a.h * (size_t)a.w * (size_t)a.c; }
static void vol_free(Vol *a) { mem_free(a->v); a->v = NULL; }

/* pixels x0 <= x < x1 of one row of the input, c channels each, to p (stride cp). half: the map is half as large and every voxel is doubled */
static inline __attribute__((always_inline)) void copy_pixels(const float *s, bool half, int c, int x0, int x1, float *p, int cp) {
    for (int x = x0; x < x1; x++, p += cp) { const float *q = s + (size_t)(half ? x / 2 : x) * (size_t)c; for (int k = 0; k < c; k++) p[k] = q[k]; }
}
static void put_row(const Vol *a, bool half, int z, int y, int x0, int x1, float *p, int cp) {
    const float *s = a->v + ((size_t)(half ? z / 2 : z) * (size_t)a->h + (size_t)(half ? y / 2 : y)) * (size_t)a->w * (size_t)a->c;
    switch (a->c) {                                                /* the sizes of the usual network, for the compiler to unroll */
    case 12: copy_pixels(s, half, 12, x0, x1, p, cp); break;
    case 24: copy_pixels(s, half, 24, x0, x1, p, cp); break;
    case 48: copy_pixels(s, half, 48, x0, x1, p, cp); break;
    default: copy_pixels(s, half, a->c, x0, x1, p, cp);
    }
}
/* 3 x 3 x 3 convolution (zeros around the map), bias, relu. low: a map of half the size, doubled, whose channels come first (NULL: none).
   use: which 4 x 4 blocks of the result are needed; the others stay 0 */
static Vol conv(const Glint *g, const Conv *o, const Vol *low, const Vol *a, const u8 *use) {
    const NnKernels *K = g->k;
    int NR = K->vl, ci = o->ci, co = o->co, cp = UP(ci, NR), cop = UP(co, NR), panels = cop / NR, T = 2;
    int D = a->d, H = a->h, W = a->w, nx = (W + 3) / 4;
    if ((low ? low->c : 0) + a->c != ci) fail("Glint: the network does not fit");
    Vol out = { NULL, D, H, W, co };
    out.v = NEW(float, vol_size(out));
    size_t row = (size_t)(T * 4 + 2) * (size_t)cp, line = (size_t)(D + 2) * (size_t)ci + (size_t)NR;     /* line: one column of tiles, all planes and one more at both ends */
    float *rows = NEW(float, row * 6), *in = NEW(float, 36 * (size_t)T * line), *mid = NEW_RAW(float, 36 * (size_t)T * (size_t)D * (size_t)cop);
    float *bias = NEW(float, cop), *px = NEW_RAW(float, 16 * cop);
    memcpy(bias, o->b, (size_t)co * sizeof(float));
    for (int y0 = 0; y0 < H; y0 += 4) for (int t0 = 0; t0 < nx; t0 += T) {
        int m = MIN(T, nx - t0), x0 = t0 * 4;
        const u8 *on = use + (size_t)(y0 / 4) * (size_t)nx + (size_t)t0;
        while (m > 0 && !on[m - 1]) m--;
        if (!m) continue;
        for (int z = 0; z < D; z++) {
            int xa = MAX(x0 - 1, 0), xb = MIN(x0 + 4 * m + 1, W);              /* the six rows under these tiles */
            memset(rows, 0, row * 6 * sizeof(float));
            for (int i = 0; i < 6; i++) {
                int y = y0 - 1 + i;
                if (y < 0 || y >= H) continue;
                float *r = rows + (size_t)i * row + (size_t)(xa - x0 + 1) * (size_t)cp;
                if (low) put_row(low, true, z, y, xa, xb, r, cp);
                put_row(a, false, z, y, xa, xb, r + (low ? low->c : 0), cp);
            }
            for (int t = 0; t < m; t++) if (on[t]) {
                const float *p[6];
                for (int i = 0; i < 6; i++) p[i] = rows + (size_t)i * row + (size_t)(t * 4) * (size_t)cp;
                K->win(p, cp, in + (size_t)t * line + (size_t)(z + 1) * (size_t)ci, (size_t)T * line);     /* writes cp - ci zeros into the next plane, which comes after */
            }
        }
        for (int f = 0; f < 36; f++) for (int q = 0; q < panels; q++) for (int t = 0; t < m; t++) if (on[t])       /* A: the planes of one tile, sliding by one plane */
            K->gemm1(D, 3 * ci, in + ((size_t)f * (size_t)T + (size_t)t) * line, ci, o->packed + ((size_t)f * (size_t)panels + (size_t)q) * 3 * (size_t)ci * (size_t)NR,
                    mid + (((size_t)f * (size_t)T + (size_t)t) * (size_t)D) * (size_t)cop + q * NR, cop);
        for (int t = 0; t < m; t++) if (on[t]) for (int z = 0; z < D; z++) {
            K->wout(mid + ((size_t)t * (size_t)D + (size_t)z) * (size_t)cop, (size_t)T * (size_t)D * (size_t)cop, cop, bias, true, px, 4 * (size_t)cop);
            int x1 = x0 + t * 4;
            for (int y = 0; y < 4 && y0 + y < H; y++) for (int x = 0; x < 4 && x1 + x < W; x++) {
                float *q = out.v + (((size_t)z * (size_t)H + (size_t)(y0 + y)) * (size_t)W + (size_t)(x1 + x)) * (size_t)co;
                const float *r = px + (y * 4 + x) * cop;
                if (co == 12) for (int c = 0; c < 12; c++) q[c] = r[c]; else for (int c = 0; c < co; c++) q[c] = r[c];
            }
        }
    }
    mem_free(rows); mem_free(in); mem_free(mid); mem_free(bias); mem_free(px);
    return out;
}
static Vol block(const Glint *g, const Conv c[2], const Vol *low, const Vol *a, u8 *const use[2]) {
    Vol x = conv(g, &c[0], low, a, use[0]), y = conv(g, &c[1], NULL, &x, use[1]);
    vol_free(&x);
    return y;
}
static Vol pool2(const Vol *a) {
    Vol o = { NULL, a->d / 2, a->h / 2, a->w / 2, a->c };
    o.v = NEW_RAW(float, vol_size(o));
    size_t W = (size_t)a->w * (size_t)a->c, P = W * (size_t)a->h;
    float *q = o.v;
    for (int z = 0; z < o.d; z++) for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++, q += a->c) {
        const float *s = a->v + (size_t)(2 * z) * P + (size_t)(2 * y) * W + (size_t)(2 * x) * (size_t)a->c;
        memcpy(q, s, (size_t)a->c * sizeof(float));
        for (int k = 1; k < 8; k++) {
            const float *r = s + (size_t)(k >> 2) * P + (size_t)(k >> 1 & 1) * W + (size_t)(k & 1) * (size_t)a->c;
            for (int c = 0; c < a->c; c++) q[c] = r[c] > q[c] ? r[c] : q[c];
        }
    }
    return o;
}
/* What has to be computed, worked out backwards from the pixels whose score is wanted. A block that is computed gets
   all 6 x 6 pixels it reads, so its values are the same, bit for bit, as when everything is computed. */
static u8 *blocks_of(const u8 *want, int h, int w) {                              /* the 4 x 4 blocks with a wanted pixel */
    int nx = (w + 3) / 4;
    u8 *b = NEW(u8, (size_t)((h + 3) / 4) * (size_t)nx);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (want[y * w + x]) b[y / 4 * nx + x / 4] = 1;
    return b;
}
static void mark_read(const u8 *use, int h, int w, u8 *want) {                    /* adds the pixels these blocks read */
    int nx = (w + 3) / 4;
    for (int b = 0; b < (h + 3) / 4; b++) for (int a = 0; a < nx; a++) if (use[b * nx + a])
        for (int y = MAX(4 * b - 1, 0); y < MIN(4 * b + 5, h); y++) for (int x = MAX(4 * a - 1, 0); x < MIN(4 * a + 5, w); x++) want[y * w + x] = 1;
}
static void plan(const u8 *want, int h, int w, u8 *use[2]) {                      /* the two convolutions of a block() */
    u8 *t = NEW(u8, (size_t)h * (size_t)w);
    use[1] = blocks_of(want, h, w);
    mark_read(use[1], h, w, t);
    use[0] = blocks_of(t, h, w);
    mem_free(t);
}
/* in: d x h x w x 2, all sides multiples of 4; want: h x w, the pixels to score; out: the score before the sigmoid */
static float *unet(const Glint *g, const Vol *in, const u8 *want) {
    int h = in->h, w = in->w, h1 = h / 2, w1 = w / 2, h2 = h / 4, w2 = w / 4;
    u8 *a0 = NEW(u8, (size_t)h * (size_t)w), *a1 = NEW(u8, (size_t)h1 * (size_t)w1), *a1b = NEW(u8, (size_t)h1 * (size_t)w1), *a2 = NEW(u8, (size_t)h2 * (size_t)w2), *a2b = NEW(u8, (size_t)h2 * (size_t)w2);
    u8 *use[5][2];                                                                /* down 0, down 1, mid, up 0, up 1 */
    plan(want, h, w, use[4]);
    mark_read(use[4][0], h, w, a0);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (a0[y * w + x]) a1[y / 2 * w1 + x / 2] = 1;
    plan(a1, h1, w1, use[3]);
    mark_read(use[3][0], h1, w1, a1b);
    for (int y = 0; y < h1; y++) for (int x = 0; x < w1; x++) if (a1b[y * w1 + x]) a2[y / 2 * w2 + x / 2] = 1;
    plan(a2, h2, w2, use[2]);
    mark_read(use[2][0], h2, w2, a2b);
    for (int y = 0; y < h1; y++) for (int x = 0; x < w1; x++) if (a2b[y / 2 * w2 + x / 2]) a1b[y * w1 + x] = 1;
    plan(a1b, h1, w1, use[1]);
    memset(a1, 0, (size_t)h1 * (size_t)w1);
    mark_read(use[1][0], h1, w1, a1);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (a1[y / 2 * w1 + x / 2]) a0[y * w + x] = 1;
    plan(a0, h, w, use[0]);
    mem_free(a0); mem_free(a1); mem_free(a1b); mem_free(a2); mem_free(a2b);

    Vol s0 = block(g, g->down[0], NULL, in, use[0]), p0 = pool2(&s0);
    Vol s1 = block(g, g->down[1], NULL, &p0, use[1]), p1 = pool2(&s1);
    vol_free(&p0);
    Vol m = block(g, g->mid, NULL, &p1, use[2]);
    vol_free(&p1);
    Vol u0 = block(g, g->up[0], &m, &s1, use[3]);
    vol_free(&m); vol_free(&s1);
    Vol u1 = block(g, g->up[1], &u0, &s0, use[4]);
    vol_free(&u0); vol_free(&s0);
    for (int i = 0; i < 5; i++) for (int k = 0; k < 2; k++) mem_free(use[i][k]);
    size_t n = (size_t)in->d * (size_t)in->h * (size_t)in->w;
    float *out = NEW_RAW(float, n);
    for (size_t i = 0; i < n; i++) { float v = g->head_b; const float *p = u1.v + i * (size_t)u1.c; for (int c = 0; c < u1.c; c++) v += p[c] * g->head_w[c]; out[i] = v; }
    vol_free(&u1);
    return out;
}

/* ================================================================================================= the network on the card */
/* The same network as a list of operations for cuda.c. A tile is one map with its planes below each other, first
   everything of the target channel, then of the others (the maps of the processor version are channels last). */
static int add_op(Net *n, OpKind kind, int in, int in2, int co) {
    Op o = { .kind = kind, .in = in, .in2 = in2, .out = n->maps, .ci = n->channels[in], .co = co, .k = 1, .stride = 1 };
    n->channels[n->maps++] = co;
    PUSH(*n, o);
    return o.out;
}
static int add_conv3(Net *n, const Conv *c, int in) {
    int out = add_op(n, OP_CONV3, in, -1, c->co);
    Op *o = &n->v[n->n - 1];
    size_t ci = (size_t)c->ci, co = (size_t)c->co;
    o->relu = true;
    o->w = NEW_RAW(float, 27 * ci * co); o->b = NEW_RAW(float, co);
    memcpy(o->b, c->b, co * sizeof(float));
    for (size_t t = 0; t < 27; t++) for (size_t i = 0; i < ci; i++) for (size_t j = 0; j < co; j++) o->w[(t * ci + i) * co + j] = c->w[(j * ci + i) * 27 + t];
    return out;
}
static Net *card_net(const Glint *g) {
    Net *n = NEW(Net, 1);
    int a = g->width;
    n->name = str_dup("Glint");
    n->channels[n->maps++] = 2;
    int s0 = add_conv3(n, &g->down[0][1], add_conv3(n, &g->down[0][0], 0));
    int s1 = add_conv3(n, &g->down[1][1], add_conv3(n, &g->down[1][0], add_op(n, OP_POOL3, s0, -1, a)));
    int m = add_conv3(n, &g->mid[1], add_conv3(n, &g->mid[0], add_op(n, OP_POOL3, s1, -1, 2 * a)));
    int u0 = add_conv3(n, &g->up[0][1], add_conv3(n, &g->up[0][0], add_op(n, OP_JOIN3, m, s1, 6 * a)));
    int u1 = add_conv3(n, &g->up[1][1], add_conv3(n, &g->up[1][0], add_op(n, OP_JOIN3, u0, s0, 3 * a)));
    n->outputs[n->n_out++] = add_op(n, OP_SUM3, u1, -1, 1);
    Op *o = &n->v[n->n - 1];
    o->w = NEW_RAW(float, a); o->b = NEW_RAW(float, 1);
    memcpy(o->w, g->head_w, (size_t)a * sizeof(float));
    o->b[0] = g->head_b;
    return n;
}
/* For tiles of d x h x w: the scores of rows cut[0] .. cut[0] + cut[2] and columns cut[1] .. cut[1] + cut[3]. The last
   two convolutions run on that part only, so its outer 2 pixels are wrong; the caller leaves them out. space: see cuda_run_to. */
static bool card_run(Glint *g, const float *in, int tiles, int d, int h, int w, const int cut[4], Map *out, float *space) {
    int level = 0, whole[4] = { 0, 0, h / 2, w / 2 };
    for (int i = 0; i < g->net->n; i++) {
        Op *o = &g->net->v[i];
        if (o->kind == OP_JOIN3) { level--; memcpy(o->cut, level ? whole : cut, sizeof o->cut); }
        o->planes = d >> level;
        if (o->kind == OP_POOL3) level++;
    }
    return cuda_run_to(g->net, in, tiles, d * h, w, out, space);
}

/* ================================================================================================= normalisation */
static int symmetric(int i, int n) { i %= 2 * n; if (i < 0) i += 2 * n; return i >= n ? 2 * n - 1 - i : i; }     /* ... 1 0 | 0 1 2 ... */
/* The medians of 7 x 7 values along one row: side holds the seven rows, `stride` values each, with three more pixels at
   both ends. Of 26 values neither the smallest nor the largest can be the median, so both go and the next value comes in,
   until three are left. BLOCK pixels at a time, four vectors or more, because each step waits for the one before it.
   Up to BLOCK values may be read behind the row's end. */
enum { BLOCK = 32 };
#define MEDIANS(NAME, TARGET, V, LOAD, STORE, MINIMUM, MAXIMUM)                                                         \
    __attribute__((optimize("O3"))) TARGET static void NAME(const float *side, int stride, float *out, int w) {          \
        enum { N = sizeof(V) / 4, M = BLOCK / N };                                                                     \
        for (int x = 0; x < w; x += BLOCK) {                                                                           \
            V v[49][M];                                                                                                \
            float m[BLOCK];                                                                                            \
            for (int k = 0; k < 49; k++) for (int j = 0; j < M; j++) v[k][j] = LOAD(side + k / 7 * stride + x + k % 7 + j * N);               \
            for (int k = 26, next = 26; ; k--) {                                                                       \
                for (int i = 0; i < k / 2; i++) EXCHANGE(v[i], v[k - 1 - i], V, MINIMUM, MAXIMUM)                       \
                for (int i = 1; i <= (k - 1) / 2; i++) EXCHANGE(v[0], v[i], V, MINIMUM, MAXIMUM)                        \
                for (int i = k / 2; i < k - 1; i++) EXCHANGE(v[i], v[k - 1], V, MINIMUM, MAXIMUM)                       \
                if (k == 3) break;                                                                                     \
                for (int j = 0; j < M; j++) v[0][j] = v[next][j];                                                      \
                next++;                                                                                                \
            }                                                                                                          \
            for (int j = 0; j < M; j++) STORE(m + j * N, v[1][j]);                                                     \
            memcpy(out + x, m, (size_t)MIN(BLOCK, w - x) * sizeof(float));                                             \
        }                                                                                                              \
    }
#define EXCHANGE(A, B, V, MINIMUM, MAXIMUM) for (int j = 0; j < M; j++) { V p = A[j], q = B[j]; A[j] = MINIMUM(p, q); B[j] = MAXIMUM(p, q); }
MEDIANS(medians_sse, , __m128, _mm_loadu_ps, _mm_storeu_ps, _mm_min_ps, _mm_max_ps)
MEDIANS(medians_avx2, __attribute__((target("avx2"))), __m256, _mm256_loadu_ps, _mm256_storeu_ps, _mm256_min_ps, _mm256_max_ps)
enum { LANES = 8 };
typedef float Lanes __attribute__((vector_size(LANES * sizeof(float))));
typedef struct { Arr in, out; float kernel[33]; void (*medians)(const float *side, int stride, float *out, int w); } Norm;
/* out = the sum of k[t] * r[t], term by term in this order (the result does not depend on the number of values done at a time) */
static inline __attribute__((always_inline)) void sum33(float *out, const float *const r[33], const float *k, int w) {
    int x = 0;
    for (; x + 4 * LANES <= w; x += 4 * LANES) {
        Lanes s[4] = {{ 0 }}, q[4];
        for (int t = 0; t < 33; t++) { memcpy(q, r[t] + x, sizeof q); float f = k[t]; s[0] += f * q[0]; s[1] += f * q[1]; s[2] += f * q[2]; s[3] += f * q[3]; }
        memcpy(out + x, s, sizeof s);
    }
    for (; x < w; x++) { float s = 0; for (int t = 0; t < 33; t++) s += k[t] * r[t][x]; out[x] = s; }
}
static inline __attribute__((always_inline)) float anscombe(u16 v) { float e = ((float)v - OFFSET) * GAIN; return 2.0f * __builtin_sqrtf((e > 0 ? e : 0) + 0.375f + 1.0f); }
static inline __attribute__((always_inline)) void normalise(const Norm *n, int z) {
    int H = n->in.h, W = n->in.w, h = (H + 3) / 4, w = (W + 3) / 4;
    const u16 *s = arr_plane(n->in, z);
    float *out = arr_plane(n->out, z), *lo = NEW_RAW(float, h * w), *med = NEW_RAW(float, h * w);
    /* background: median of 7 x 7 in the image with every fourth pixel ... */
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) lo[y * w + x] = anscombe(s[(size_t)(4 * y) * (size_t)W + (size_t)(4 * x)]);
    float *side = NEW_RAW(float, (w + 6 + BLOCK) * 7);                             /* the seven rows, with three mirrored pixels at both ends */
    for (int y = 0; y < h; y++) {
        for (int k = 0; k < 7; k++) {
            const float *q = lo + symmetric(y + k - 3, h) * w;
            float *o = side + k * (w + 6 + BLOCK);
            for (int x = -3; x < w + 3; x++) o[x + 3] = q[x >= 0 && x < w ? x : symmetric(x, w)];
            for (int x = w + 6; x < w + 6 + BLOCK; x++) o[x] = 0;
        }
        n->medians(side, w + 6 + BLOCK, med + y * w, w);
    }
    mem_free(side); mem_free(lo);
    /* ... enlarged and smoothed, row by row: only the 33 enlarged rows that the next row needs are kept, so all of this
       stays in the processor's cache */
    float *ring = NEW_RAW(float, 33 * (W + 4)), *col = NEW_RAW(float, w + 1), *wide = NEW_RAW(float, W + 32), *back = NEW_RAW(float, W);
    const float *r[33], *shifted[33];
    for (int k = 0; k < 33; k++) shifted[k] = wide + k;
    for (int y = 0, made = 0; y < H; y++) {
        for (; made < H && made <= y + 16; made++) {
            int y0 = MIN(made / 4, h - 1), y1 = MIN(y0 + 1, h - 1);
            float wy = y0 == h - 1 ? 0 : (float)(made % 4) / 4, *o = ring + made % 33 * (W + 4);
            for (int x = 0; x < w; x++) col[x] = med[y0 * w + x] * (1 - wy) + med[y1 * w + x] * wy;
            for (int x = 0; x < w - 1; x++) for (int i = 0; i < 4; i++) { float wx = (float)i / 4; o[4 * x + i] = col[x] * (1 - wx) + col[x + 1] * wx; }
            for (int x = 4 * (w - 1); x < W; x++) o[x] = col[w - 1];
        }
        for (int k = 0; k < 33; k++) r[k] = ring + symmetric(y + k - 16, H) % 33 * (W + 4);
        sum33(wide + 16, r, n->kernel, W);
        for (int x = -16; x < 0; x++) wide[x + 16] = wide[16 + symmetric(x, W)];
        for (int x = W; x < W + 16; x++) wide[x + 16] = wide[16 + symmetric(x, W)];
        sum33(back, shifted, n->kernel, W);
        const u16 *p = s + (size_t)y * (size_t)W;
        float *o = out + (size_t)y * (size_t)W;
        for (int x = 0; x < W; x++) o[x] = anscombe(p[x]) - back[x];
    }
    mem_free(med); mem_free(ring); mem_free(col); mem_free(wide); mem_free(back);
}
/* the same twice, for processors with and without AVX2; both without merged multiplications and additions, so equal */
__attribute__((optimize("O3", "no-math-errno"), target("avx2"))) static void normalise_avx2(void *ctx, int z) { normalise(ctx, z); }
__attribute__((optimize("O3", "no-math-errno"))) static void normalise_plane(void *ctx, int z) { normalise(ctx, z); }
Arr glint_normalise(Arr stack) {
    if (stack.type != U16) fail("Glint needs 16-bit images");
    Norm n = { stack, arr_new(F32, stack.d, stack.h, stack.w), { 0 }, medians_sse };
    double k[33], sum = 0, sigma = 31 / 8.0;
    for (int i = 0; i < 33; i++) sum += k[i] = exp(-0.5 * ((i - 16) / sigma) * ((i - 16) / sigma));
    for (int i = 0; i < 33; i++) n.kernel[i] = (float)(k[i] / sum);
    __builtin_cpu_init();
    bool avx2 = __builtin_cpu_supports("avx2");
    if (avx2) n.medians = medians_avx2;
    parallel_for(stack.d, avx2 ? normalise_avx2 : normalise_plane, &n);
    return n.out;
}

/* ================================================================================================= score and candidates */
/* `score` holds the network's value before the sigmoid, -infinity where nothing was computed. The sigmoid is worked out
   only where a candidate can be, which is less than one voxel in a hundred. */
static inline float sigmoid(float r) { return 1.0f / (1.0f + expf(-r)); }
typedef struct { const Glint *g; const Arr *norm; int channels, target; const u8 *near; float *score; int d, h, w; int *todo; bool *skip; } Score;
typedef struct { int y0, x0, ye, xe, ya, xa, th, tw; } Tile;                      /* the part it is for, y0 .. ye, x0 .. xe; where it starts; its size */
static Tile tile_at(const Score *s, int job) {
    int y0 = s->todo[2 * job], x0 = s->todo[2 * job + 1], ya = MAX(0, y0 - OVERLAP), xa = MAX(0, x0 - OVERLAP);
    return (Tile){ y0, x0, MIN(s->h, y0 + STEP), MIN(s->w, x0 + STEP), ya, xa, MIN(s->h, y0 + STEP + OVERLAP) - ya, MIN(s->w, x0 + STEP + OVERLAP) - xa };
}
static Vol tile_shape(const Score *s, Tile t) { return (Vol){ NULL, UP(s->d, 4), UP(t.th, 4), UP(t.tw, 4), 2 }; }
static void tile_input(const Score *s, Tile t, Vol in) {                          /* planes repeat the last one, rows and columns are mirrored */
    int ya = t.ya, xa = t.xa, th = t.th, tw = t.tw;
    float *p = in.v;
    for (int z = 0; z < in.d; z++) for (int y = 0; y < in.h; y++) for (int x = 0; x < in.w; x++, p += 2) {
        size_t at = ((size_t)MIN(z, s->d - 1) * (size_t)s->h + (size_t)(ya + (y < th ? y : 2 * th - 2 - y))) * (size_t)s->w + (size_t)(xa + (x < tw ? x : 2 * tw - 2 - x));
        float other = s->channels > 1 ? -INFINITY : 0;
        for (int c = 0; c < s->channels; c++) if (c != s->target) { float v = ((const float *)s->norm[c].p)[at]; other = v > other ? v : other; }
        p[0] = ((const float *)s->norm[s->target].p)[at]; p[1] = other;
    }
}
static void score_tile(void *ctx, int job) {
    const Score *s = ctx;
    check_cancel();
    Tile t = tile_at(s, job);
    int y0 = t.y0, x0 = t.x0, ye = t.ye, xe = t.xe, ya = t.ya, xa = t.xa;
    Vol in = tile_shape(s, t);
    in.v = NEW_RAW(float, vol_size(in));
    tile_input(s, t, in);
    /* scores are wanted in the middle of the tile, up to 2 px from the wanted area (a peak looks 2 px around itself) */
    u8 *want = NEW(u8, (size_t)in.h * (size_t)in.w);
    for (int y = y0; y < ye; y++) for (int x = x0; x < xe; x++) {
        u8 *q = &want[(y - ya) * in.w + (x - xa)];
        if (!s->near) { *q = 1; continue; }
        for (int b = MAX(y - 2, 0); b <= MIN(y + 2, s->h - 1) && !*q; b++) for (int a = MAX(x - 2, 0); a <= MIN(x + 2, s->w - 1); a++) if (s->near[(size_t)b * (size_t)s->w + (size_t)a]) { *q = 1; break; }
    }
    float *r = unet(s->g, &in, want);
    for (int z = 0; z < s->d; z++) for (int y = y0; y < ye; y++) for (int x = x0; x < xe; x++)
        s->score[((size_t)z * (size_t)s->h + (size_t)y) * (size_t)s->w + (size_t)x] = want[(y - ya) * in.w + (x - xa)] ? r[((size_t)z * (size_t)in.h + (size_t)(y - ya)) * (size_t)in.w + (size_t)(x - xa)] : -INFINITY;
    mem_free(r); mem_free(in.v); mem_free(want);
}
/* ---- the same on the graphics card, several tiles at a time ---- */
static bool card_wanted;
void glint_use_card(bool on) { card_wanted = on; }
void glint_rest(void) { cuda_keep(false); }
enum { TOGETHER = 8 };
static double card_clock[2 + 256], host_clock[7];                                   /* seconds: see cuda.h; see glint_card_times */
/* the seconds since the last call, for the log; all: how long everything took */
char *glint_card_times(const Glint *g, double all) {
    static const char *const names[] = { [OP_CONV3] = "conv", [OP_POOL3] = "pool", [OP_JOIN3] = "join", [OP_SUM3] = "sum" };
    Buf b = {0};
    double sum = 0;
    if (!g->net) return str_dup("");
    for (int i = 0; i < g->net->n; i++) sum += card_clock[2 + i];
    double known = sum + card_clock[0] + card_clock[1];
    for (int i = 0; i < COUNT(host_clock); i++) known += host_clock[i];
    buf_fmt(&b, "cutting tiles %.2f, copying to the card %.2f, network %.2f, copying back %.2f, scores %.2f, peaks %.2f, first test %.2f, empty tiles %.2f, memory %.2f, rest of the card's work %.2f, other %.2f; network:",
            host_clock[0], card_clock[0], sum, card_clock[1], host_clock[1], host_clock[2], host_clock[3], host_clock[4], host_clock[5], host_clock[6], all - known);
    for (int i = 0; i < g->net->n; i++) { const Op *o = &g->net->v[i]; buf_fmt(&b, " %s %d>%d %.2f%s", names[o->kind], o->ci, o->co, card_clock[2 + i], i + 1 < g->net->n ? "," : ""); }
    memset(card_clock, 0, sizeof card_clock); memset(host_clock, 0, sizeof host_clock);
    return b.v;
}
typedef struct { const Score *s; int job[TOGETHER], n; Vol in; size_t size; int cut[4]; const float *r; } CardTiles;
__attribute__((optimize("O3"))) static void card_input(void *ctx, int i) {                                        /* tile_input, the target first, then the others */
    const CardTiles *c = ctx;
    const Score *s = c->s;
    Tile t = tile_at(s, c->job[i]);
    size_t n = c->size / 2, W = (size_t)c->in.w;
    float *a = c->in.v + (size_t)i * c->size;
    for (int z = 0; z < c->in.d; z++) for (int y = 0; y < c->in.h; y++, a += W) {
        size_t at = ((size_t)MIN(z, s->d - 1) * (size_t)s->h + (size_t)(t.ya + (y < t.th ? y : 2 * t.th - 2 - y))) * (size_t)s->w + (size_t)t.xa;
        float *b = a + n;
        memcpy(a, (const float *)s->norm[s->target].p + at, (size_t)t.tw * sizeof(float));
        for (int x = 0; x < t.tw; x++) b[x] = s->channels > 1 ? -INFINITY : 0;
        for (int k = 0; k < s->channels; k++) if (k != s->target) { const float *q = (const float *)s->norm[k].p + at; for (int x = 0; x < t.tw; x++) b[x] = q[x] > b[x] ? q[x] : b[x]; }
        for (int x = t.tw; x < c->in.w; x++) { a[x] = a[2 * t.tw - 2 - x]; b[x] = b[2 * t.tw - 2 - x]; }
    }
}
static void card_scores(void *ctx, int i) {
    const CardTiles *c = ctx;
    const Score *s = c->s;
    Tile t = tile_at(s, c->job[i]);
    size_t H = (size_t)c->cut[2], W = (size_t)c->cut[3];
    const float *r = c->r + (size_t)i * (size_t)c->in.d * H * W;
    for (int z = 0; z < s->d; z++) for (int y = t.y0; y < t.ye; y++)
        memcpy(s->score + ((size_t)z * (size_t)s->h + (size_t)y) * (size_t)s->w + (size_t)t.x0,
               r + ((size_t)z * H + (size_t)(y - t.ya - c->cut[0])) * W + (size_t)(t.x0 - t.xa - c->cut[1]), (size_t)(t.xe - t.x0) * sizeof(float));
}
/* A small piece of the first tile through card and processor, once. The sums are made in another order, so the scores differ in the last digits. */
static bool card_agrees(Glint *g, const Vol *in) {
    int d = MIN(in->d, 16), h = MIN(in->h, 48), w = MIN(in->w, 48), cut[4] = { 6, 6, h - 12, w - 12 };
    size_t n = (size_t)d * (size_t)h * (size_t)w;
    Vol a = { NULL, d, h, w, 2 };                                                   /* for the processor; b: the same values for the card */
    a.v = NEW_RAW(float, 2 * n);
    float *b = NEW_RAW(float, 2 * n);
    for (size_t i = 0; i < n; i++) for (int k = 0; k < 2; k++) {
        size_t z = i / (size_t)(h * w), y = i / (size_t)w % (size_t)h, x = i % (size_t)w;
        a.v[2 * i + (size_t)k] = b[(size_t)k * n + i] =
            in->v[(((size_t)(k * in->d + (in->d - d) / 2) + z) * (size_t)in->h + (size_t)((in->h - h) / 2) + y) * (size_t)in->w + (size_t)((in->w - w) / 2) + x];
    }
    Map m = {0};
    double worst = 0;
    bool ran = card_run(g, b, 1, d, h, w, cut, &m, NULL);
    if (ran) {
        u8 *want = NEW(u8, (size_t)h * (size_t)w);
        memset(want, 1, (size_t)h * (size_t)w);
        float *r = unet(g, &a, want);
        for (int z = 0; z < d; z++) for (int y = 8; y < h - 8; y++) for (int x = 8; x < w - 8; x++) {
            double e = fabs(1 / (1 + exp(-(double)m.v[(z * cut[2] + y - 6) * cut[3] + x - 6])) - 1 / (1 + exp(-(double)r[(z * h + y) * w + x])));
            if (!(e <= worst)) worst = e <= 1 ? e : 1;
        }
        mem_free(r); mem_free(want);
        if (worst > 1e-3) log_line("Glint: the graphics card computes other scores than the processor (largest difference %.2g): the processor does it", worst);
        else log_line("Glint runs on the graphics card: %s (scores compared with the processor: largest difference %.1e)", cuda_name(), worst);
    }
    mem_free(a.v); mem_free(b); mem_free(m.v);
    return ran && worst <= 1e-3;
}
static double card_seconds(const Glint *g) { double t = 0; for (int i = 0; i < g->net->n + 2; i++) t += card_clock[i]; return t; }
/* scores as many tiles as the card can do; the others stay in s->todo. Returns how many are left. */
static int score_on_card(Glint *g, const Score *s, int n) {
    if (!card_wanted || !cuda_ready() || g->card < 0 || n < 1) return n;
    if (!g->net) g->net = card_net(g);
    bool *done = NEW(bool, n);
    int left = n;
    cuda_clock = card_clock;
    /* tiles and results of one round: the same memory every round, because new memory costs time, on Windows most of all */
    size_t most = (size_t)TOGETHER * (size_t)UP(s->d, 4) * TILE;
    float *space_in = NEW_RAW(float, most * TILE * 2), *space_out = NEW_RAW(float, most * TILE);
    cuda_keep(true);
    for (int first = 0; first < n; first++) {
        if (done[first]) continue;
        check_cancel();
        Tile a = tile_at(s, first);
        CardTiles c = { .s = s, .in = tile_shape(s, a) };
        for (int j = first; j < n && c.n < TOGETHER; j++) {                       /* tiles of the same shape */
            Tile t = tile_at(s, j);
            if (!done[j] && t.th == a.th && t.tw == a.tw && t.y0 - t.ya == a.y0 - a.ya && t.x0 - t.xa == a.x0 - a.xa) c.job[c.n++] = j;
        }
        c.size = vol_size(c.in);
        c.in.v = space_in;
        double tic = now();
        parallel_for(c.n, card_input, &c);
        host_clock[0] += now() - tic;
        if (!g->card) {
            double before[COUNT(card_clock)];                                       /* the test is counted as one thing */
            tic = now();
            memcpy(before, card_clock, sizeof before);
            g->card = card_agrees(g, &c.in) ? 1 : -1;
            memcpy(card_clock, before, sizeof before);
            host_clock[3] += now() - tic;
        }
        c.cut[0] = MAX(a.y0 - a.ya - 2, 0); c.cut[2] = MIN(a.ye - a.ya + 2, c.in.h) - c.cut[0];
        c.cut[1] = MAX(a.x0 - a.xa - 2, 0); c.cut[3] = MIN(a.xe - a.xa + 2, c.in.w) - c.cut[1];
        Map m = {0};
        double on_card = card_seconds(g);
        tic = now();
        bool ran = g->card > 0 && card_run(g, c.in.v, c.n, c.in.d, c.in.h, c.in.w, c.cut, &m, space_out);
        host_clock[6] += now() - tic - (card_seconds(g) - on_card);
        if (ran) {
            c.r = m.v;
            tic = now();
            parallel_for(c.n, card_scores, &c);
            host_clock[1] += now() - tic;
            for (int i = 0; i < c.n; i++) done[c.job[i]] = true;
            left -= c.n;
        }
        if (!ran) break;
    }
    double tic = now();
    mem_free(space_in); mem_free(space_out);
    host_clock[5] += now() - tic;
    cuda_clock = NULL;
    int k = 0;
    for (int i = 0; i < n; i++) if (!done[i]) { s->todo[2 * k] = s->todo[2 * i]; s->todo[2 * k + 1] = s->todo[2 * i + 1]; k++; }
    mem_free(done);
    return left;
}

typedef struct { GlintPeak *v; int n, cap; } PeakList;
typedef struct { const Score *s; PeakList *plane; } Find;
static double offset_of(float a, float b, float c) {                              /* top of the parabola through three points */
    float den = a - 2 * b + c;
    if (!(den < 0)) return 0;
    float o = 0.5f * (a - c) / den;
    return CLAMP(o, -0.5f, 0.5f);
}
#define LOWEST (-7.0f)                                                              /* sigmoid(-7) = 0.0009: no candidate, 1e-3 is the lowest score kept */
__attribute__((optimize("O3"))) static bool any_above(const float *p) { int n = 0; for (int i = 0; i < 16; i++) n |= p[i] >= LOWEST; return n; }
static void find_peaks(void *ctx, int z) {
    const Find *f = ctx;
    const Score *s = f->s;
    size_t W = (size_t)s->w, P = W * (size_t)s->h;
    PeakList l = {0};
    for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) {
        const float *p = s->score + (size_t)z * P + (size_t)y * W + (size_t)x;
        if (x % 16 == 0 && x + 16 <= s->w && !any_above(p)) { x += 15; continue; }
        if (!(*p >= LOWEST) || (s->near && !s->near[(size_t)y * W + (size_t)x])) continue;
        /* a neighbour that is clearly higher ends it without working out any score; above 5 the scores come too close
           together for that. The nearest ones first: next to a spot one of them nearly always is. */
        float clear = *p < 5 ? *p + 1e-3f : INFINITY;
        if ((x > 0 && p[-1] > clear) || (x < s->w - 1 && p[1] > clear) || (y > 0 && *(p - W) > clear) || (y < s->h - 1 && *(p + W) > clear) ||
            (z > 0 && *(p - P) > clear) || (z < s->d - 1 && *(p + P) > clear)) continue;
        bool top = true;
        for (int c = MAX(z - 1, 0); c <= MIN(z + 1, s->d - 1) && top; c++) for (int b = MAX(y - 2, 0); b <= MIN(y + 2, s->h - 1) && top; b++) {
            const float *q = s->score + (size_t)c * P + (size_t)b * W;
            for (int a = MAX(x - 2, 0); a <= MIN(x + 2, s->w - 1); a++) if (q[a] > clear) { top = false; break; }
        }
        if (!top) continue;
        float v = sigmoid(*p);
        if (!(v >= 1e-3f)) continue;
        for (int c = MAX(z - 1, 0); c <= MIN(z + 1, s->d - 1) && top; c++) for (int b = MAX(y - 2, 0); b <= MIN(y + 2, s->h - 1) && top; b++) {
            const float *q = s->score + (size_t)c * P + (size_t)b * W;
            for (int a = MAX(x - 2, 0); a <= MIN(x + 2, s->w - 1); a++) if (q[a] > *p - 1e-3f && sigmoid(q[a]) > v) { top = false; break; }      /* (rounding: a hair lower may still give the same score) */
        }
        if (!top) continue;
        GlintPeak k = { z, y, x, v, z, y, x };                                      /* at the border the voxel itself stands in for the missing neighbour */
        k.z += offset_of(z > 0 ? sigmoid(*(p - P)) : v, v, z < s->d - 1 ? sigmoid(*(p + P)) : v);
        k.y += offset_of(y > 0 ? sigmoid(*(p - W)) : v, v, y < s->h - 1 ? sigmoid(*(p + W)) : v);
        k.x += offset_of(x > 0 ? sigmoid(p[-1]) : v, v, x < s->w - 1 ? sigmoid(p[1]) : v);
        PUSH(l, k);
    }
    f->plane[z] = l;
}
static void nothing_there(void *ctx, int i) {                                    /* a tile that is not run */
    const Score *s = ctx;
    int nx = (s->w + STEP - 1) / STEP, y0 = i / nx * STEP, x0 = i % nx * STEP;
    if (!s->skip[i]) return;
    for (int z = 0; z < s->d; z++) for (int y = y0; y < MIN(y0 + STEP, s->h); y++) for (int x = x0; x < MIN(x0 + STEP, s->w); x++)
        s->score[((size_t)z * (size_t)s->h + (size_t)y) * (size_t)s->w + (size_t)x] = -INFINITY;
}
GlintPeaks glint_candidates(Glint *g, const Arr *norm, int channels, int target, const u8 *near, Arr *space) {
    Arr t = norm[target];
    for (int c = 0; c < channels; c++) if (norm[c].type != F32 || norm[c].d != t.d || norm[c].h != t.h || norm[c].w != t.w) fail("Glint: the spot channels of an image must have the same size");
    Arr map = space && space->p ? *space : (Arr){ F32, t.d, t.h, t.w, NEW_RAW(float, arr_count(t)) };
    if (map.type != F32 || arr_count(map) != arr_count(t)) fail("Glint: the space for the scores has the wrong size");
    GlintPeaks out = {0};
    int ny = (t.h + STEP - 1) / STEP, nx = (t.w + STEP - 1) / STEP;
    Score s = { g, norm, channels, target, near, map.p, t.d, t.h, t.w, NEW(int, 2 * ny * nx), NEW(bool, ny * nx) };
    for (int y = 0; y < t.h; y += STEP) for (int x = 0; x < t.w; x += STEP) {
        out.tiles++;
        bool any = !near;
        for (int b = y; b < MIN(y + STEP, t.h) && !any; b++) for (int a = x; a < MIN(x + STEP, t.w); a++) if (near[(size_t)b * (size_t)t.w + (size_t)a]) { any = true; break; }
        if (any) { s.todo[2 * out.tiles_run] = y; s.todo[2 * out.tiles_run + 1] = x; out.tiles_run++; }
        else s.skip[out.tiles - 1] = true;
    }
    double tic = now();
    parallel_for(out.tiles, nothing_there, &s);
    host_clock[4] += now() - tic;
    int left = score_on_card(g, &s, out.tiles_run);
    out.tiles_card = out.tiles_run - left;
    parallel_for(left, score_tile, &s);
    Find f = { &s, NEW(PeakList, t.d) };
    tic = now();
    parallel_for(t.d, find_peaks, &f);
    host_clock[2] += now() - tic;
    for (int z = 0; z < t.d; z++) { for (int i = 0; i < f.plane[z].n; i++) PUSH(out, f.plane[z].v[i]); mem_free(f.plane[z].v); }
    mem_free(f.plane); mem_free(s.todo); mem_free(s.skip);
    if (space) *space = map; else arr_free(&map);
    return out;
}

/* ================================================================================================= the cut */
double glint_valley(const GlintPeaks *p, const u8 *mask, int h, int w, int *inside) {
    enum { BINS = 20 };
    double raw[BINS] = {0}, s[BINS], best = GLINT_NO_VALLEY, low = INFINITY;
    int n = 0;
    for (int i = 0; i < p->n; i++) {
        const GlintPeak *k = &p->v[i];
        if (mask && (k->vy >= h || k->vx >= w || !mask[(size_t)k->vy * (size_t)w + (size_t)k->vx])) continue;
        n++;
        raw[MIN((int)((double)k->score * BINS), BINS - 1)]++;
    }
    if (inside) *inside = n;
    for (int i = 0; i < BINS; i++) s[i] = (raw[MAX(i - 1, 0)] + 2 * raw[i] + raw[MIN(i + 1, BINS - 1)]) / 4;
    /* the deepest valley between 0.2 and 0.8 that is followed by a clear rise; the last one of equal depth */
    for (int i = 4; i < 16; i++) {
        bool rise = false;
        for (int k = i + 1; k < BINS; k++) if (s[k] - s[i] > 2 * sqrt(MAX(s[k], 1e-9))) rise = true;
        if (rise && s[i] <= low) { low = s[i]; best = (i + 0.5) / BINS; }
    }
    return best;
}
Table glint_spots(const GlintPeaks *p, double cut, int d, int h, int w) {
    Table t = { NEW(i64, (size_t)p->n * 3 + 1), 0, 3 };
    for (int i = 0; i < p->n; i++) {
        const GlintPeak *k = &p->v[i];
        if (k->score < cut) continue;
        i64 *o = t.v + (size_t)t.n++ * 3;
        o[0] = CLAMP(round_even(k->z), 0, d - 1); o[1] = CLAMP(round_even(k->y), 0, h - 1); o[2] = CLAMP(round_even(k->x), 0, w - 1);
    }
    return t;
}
u8 *glint_grow(const Arr *masks, int h, int w, int px) {
    int far = px + 1;
    i32 *dist = NEW_RAW(i32, (size_t)h * (size_t)w);                               /* steps to the nearest cell */
#define AT(y, x) dist[(size_t)(y) * (size_t)w + (size_t)(x)]
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) AT(y, x) = y < masks->h && x < masks->w && arr_get(*masks, (size_t)y * (size_t)masks->w + (size_t)x) > 0 ? 0 : far;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { if (y) AT(y, x) = MIN(AT(y, x), AT(y - 1, x) + 1); if (x) AT(y, x) = MIN(AT(y, x), AT(y, x - 1) + 1); }
    for (int y = h - 1; y >= 0; y--) for (int x = w - 1; x >= 0; x--) { if (y < h - 1) AT(y, x) = MIN(AT(y, x), AT(y + 1, x) + 1); if (x < w - 1) AT(y, x) = MIN(AT(y, x), AT(y, x + 1) + 1); }
#undef AT
    u8 *out = NEW(u8, (size_t)h * (size_t)w);
    for (size_t i = 0; i < (size_t)h * (size_t)w; i++) out[i] = dist[i] <= px;
    mem_free(dist);
    return out;
}
