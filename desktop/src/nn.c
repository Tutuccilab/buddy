#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "cuda.h"
#include "nn.h"

/* ================================================================================================= the networks */
static int new_map(Net *n, int c) { if (n->maps >= 256) fail("network too large"); n->channels[n->maps] = c; return n->maps++; }
static Op *add_op(Net *n, OpKind k, int in, int in2, int co) {
    Op o = { .kind = k, .in = in, .in2 = in2, .ci = n->channels[in], .co = co, .k = 1, .stride = 1 };
    o.out = new_map(n, co);
    PUSH(*n, o);
    return &n->v[n->n - 1];
}
static float *vec(Weights *w, const char *base, const char *name, int n) {
    char s[200]; snprintf(s, sizeof s, "%s%s", base, name);
    Tensor *t = weights_get(w, s);
    if ((int)t->n != n) fail("%s: %s has %d values, expected %d", w->path, s, (int)t->n, n);
    float *v = NEW_RAW(float, n);
    memcpy(v, t->v, sizeof(float) * (size_t)n);
    return v;
}
static void batch_norm(Weights *w, const char *base, int n, float **a, float **b) {
    float *g = vec(w, base, ".weight", n), *be = vec(w, base, ".bias", n), *m = vec(w, base, ".running_mean", n), *v = vec(w, base, ".running_var", n);
    for (int i = 0; i < n; i++) { double s = g[i] / sqrt((double)v[i] + 1e-5); be[i] = (float)(be[i] - m[i] * s); g[i] = (float)s; }
    mem_free(m); mem_free(v);
    *a = g; *b = be;
}
static int affine(Net *n, Weights *w, const char *base, int in, bool relu) {
    Op *o = add_op(n, OP_AFFINE, in, -1, n->channels[in]);
    batch_norm(w, base, o->ci, &o->w, &o->b);
    o->relu = relu;
    return o->out;
}
static int conv(Net *n, Weights *w, const char *base, int in, int stride, bool mirror, bool relu, const char *bn) {
    char s[200]; snprintf(s, sizeof s, "%s.weight", base);
    Tensor *t = weights_get(w, s);
    int co = t->shape[0], ci = t->shape[1], k = t->shape[2];
    if (t->ndim != 4 || ci != n->channels[in] || k != t->shape[3]) fail("%s: %s does not fit this network", w->path, s);
    Op *o = add_op(n, OP_CONV, in, -1, co);
    o->k = k; o->stride = stride; o->mirror = mirror; o->relu = relu;
    o->w = NEW_RAW(float, (size_t)k * (size_t)k * (size_t)ci * (size_t)co);
    for (int c = 0; c < co; c++) for (int i = 0; i < ci; i++) for (int y = 0; y < k; y++) for (int x = 0; x < k; x++)
        o->w[((size_t)(y * k + x) * (size_t)ci + (size_t)i) * (size_t)co + (size_t)c] = t->v[((size_t)c * (size_t)ci + (size_t)i) * (size_t)(k * k) + (size_t)(y * k + x)];
    snprintf(s, sizeof s, "%s.bias", base);
    o->b = weights_has(w, s) ? vec(w, base, ".bias", co) : NEW(float, co);
    if (bn) {                                              /* the batch norm behind the convolution is folded into it */
        float *a, *b;
        batch_norm(w, bn, co, &a, &b);
        size_t m = (size_t)k * (size_t)k * (size_t)ci;
        for (size_t i = 0; i < m; i++) for (int c = 0; c < co; c++) o->w[i * (size_t)co + (size_t)c] *= a[c];
        for (int c = 0; c < co; c++) o->b[c] = o->b[c] * a[c] + b[c];
        mem_free(a); mem_free(b);
    }
    return o->out;
}
static int add(Net *n, int a, int b, bool relu) { Op *o = add_op(n, OP_ADD, a, b, n->channels[a]); o->relu = relu; return o->out; }
static int linear(Net *n, Weights *w, const char *base, int in) {
    char s[200]; snprintf(s, sizeof s, "%s.weight", base);
    Tensor *t = weights_get(w, s);
    if (t->shape[1] != n->channels[in]) fail("%s: %s does not fit this network", w->path, s);
    Op *o = add_op(n, OP_LINEAR, in, -1, t->shape[0]);
    o->w = NEW_RAW(float, t->n); memcpy(o->w, t->v, t->n * sizeof(float));
    o->b = vec(w, base, ".bias", o->co);
    return o->out;
}

/* Omnipose: batch norm, relu, convolution; mirrored padding */
static int bconv(Net *n, Weights *w, const char *base, int in, bool relu) {
    char a[160], c[160];
    snprintf(a, sizeof a, "%s.0", base); snprintf(c, sizeof c, "%s.%d", base, relu ? 2 : 1);
    return conv(n, w, c, affine(n, w, a, in, relu), 1, true, false, NULL);
}
static int bstyle(Net *n, Weights *w, const char *base, int in, int style) {
    char f[160], c[160];
    snprintf(f, sizeof f, "%s.full", base); snprintf(c, sizeof c, "%s.conv", base);
    int v = linear(n, w, f, style);
    return bconv(n, w, c, add_op(n, OP_ADD_VECTOR, in, v, n->channels[in])->out, true);
}
Net *net_omnipose(Weights *w, const char *name) {
    Net *n = NEW(Net, 1);
    n->name = str_dup(name);
    int x = new_map(n, weights_get(w, "downsample.down.res_down_0.conv.conv_0.0.weight")->shape[0]), xd[4];
    char b[120], s[160];
#define SUB(fmt, ...) (snprintf(s, sizeof s, "%s" fmt, b, ##__VA_ARGS__), s)
    for (int i = 0; i < 4; i++) {
        snprintf(b, sizeof b, "downsample.down.res_down_%d", i);
        if (i) { Op *o = add_op(n, OP_MAXPOOL, x, -1, n->channels[x]); o->k = 2; o->stride = 2; x = o->out; }
        int p = bconv(n, w, SUB(".proj"), x, false);
        int c = bconv(n, w, SUB(".conv.conv_1"), bconv(n, w, SUB(".conv.conv_0"), x, true), true);
        x = add(n, p, c, false);
        c = bconv(n, w, SUB(".conv.conv_3"), bconv(n, w, SUB(".conv.conv_2"), x, true), true);
        xd[i] = x = add(n, x, c, false);
    }
    Op *m = add_op(n, OP_MEAN, x, -1, n->channels[x]); m->relu = true;
    int style = m->out;
    for (int i = 3; i >= 0; i--) {
        snprintf(b, sizeof b, "upsample.up.res_up_%d", i);
        if (i < 3) x = add_op(n, OP_UP2, x, -1, n->channels[x])->out;
        int p = bconv(n, w, SUB(".proj"), x, false);
        int c = add(n, bconv(n, w, SUB(".conv.conv_0"), x, true), xd[i], false);
        x = add(n, p, bstyle(n, w, SUB(".conv.conv_1"), c, style), false);
        c = bstyle(n, w, SUB(".conv.conv_2"), x, style);
        x = add(n, x, bstyle(n, w, SUB(".conv.conv_3"), c, style), false);
    }
    n->outputs[n->n_out++] = bconv(n, w, "output", x, true);
    return n;
}
/* The bud model: ResNet-34 encoder, U-Net decoder, a class head on the deepest features */
Net *net_bud(Weights *w, const char *name) {
    Net *n = NEW(Net, 1);
    n->name = str_dup(name);
    int x = new_map(n, weights_get(w, "net.encoder.conv1.weight")->shape[1]);
    char s[120], t[120];
    x = add_op(n, OP_BILINEAR2, x, -1, n->channels[x])->out;
    int skip[5], k = 0;
    skip[k++] = x = conv(n, w, "net.encoder.conv1", x, 2, false, true, "net.encoder.bn1");
    Op *o = add_op(n, OP_MAXPOOL, x, -1, 64); o->k = 3; o->stride = 2; x = o->out;
    static const int blocks[4] = { 3, 4, 6, 3 };
    for (int l = 0; l < 4; l++) {
        for (int b = 0; b < blocks[l]; b++) {
            int y = x, st = b == 0 && l > 0 ? 2 : 1;
#define P(buf, tail) (snprintf(buf, sizeof buf, "net.encoder.layer%d.%d.%s", l + 1, b, tail), buf)
            x = conv(n, w, P(s, "conv1"), x, st, false, true, P(t, "bn1"));
            x = conv(n, w, P(s, "conv2"), x, 1, false, false, P(t, "bn2"));
            if (st == 2) y = conv(n, w, P(s, "downsample.0"), y, 2, false, false, P(t, "downsample.1"));
            x = add(n, x, y, true);
        }
        skip[k++] = x;
    }
    int deep = x;
    for (int b = 0; b < 5; b++) {
        x = add_op(n, OP_UP2, x, -1, n->channels[x])->out;
        if (b < 4) x = add_op(n, OP_CONCAT, x, skip[3 - b], n->channels[x] + n->channels[skip[3 - b]])->out;
        for (int c = 1; c <= 2; c++) {
            snprintf(s, sizeof s, "net.decoder.blocks.%d.conv%d.0", b, c); snprintf(t, sizeof t, "net.decoder.blocks.%d.conv%d.1", b, c);
            x = conv(n, w, s, x, 1, false, true, t);
        }
    }
    n->outputs[n->n_out++] = conv(n, w, "net.segmentation_head.0", x, 1, false, false, NULL);
    n->outputs[n->n_out++] = linear(n, w, "net.classification_head.3", add_op(n, OP_MEAN, deep, -1, 512)->out);
    return n;
}
void net_free(Net *n) {
    if (!n) return;
    cuda_net_free(n);
    for (int i = 0; i < n->n; i++) { mem_free(n->v[i].w); mem_free(n->v[i].b); mem_free(n->v[i].packed); }
    mem_free(n->v); mem_free(n->name); mem_free(n);
}

/* ================================================================================================= the processor version */
#define DECLARE(s) \
    void gemm_##s(int, int, const float *, int, const float *, float *, int, bool); \
    void gemm1_##s(int, int, const float *, int, const float *, float *, int); \
    void wino_in_##s(const float *const[6], int, float *, size_t); \
    void wino_out_##s(const float *, size_t, int, const float *, bool, float *, size_t);
DECLARE(sse) DECLARE(avx2) DECLARE(avx512)
static NnKernels K;
static void pick(void) {
    if (K.vl) return;
    const char *e = getenv("BUDDY_CPU");
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx512f") && (!e || str_eq(e, "avx512"))) { K.gemm = gemm_avx512; K.gemm1 = gemm1_avx512; K.win = wino_in_avx512; K.wout = wino_out_avx512; K.name = "processor (AVX-512)"; K.vl = 16; }
    else if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && !str_eq(e, "sse")) { K.gemm = gemm_avx2; K.gemm1 = gemm1_avx2; K.win = wino_in_avx2; K.wout = wino_out_avx2; K.name = "processor (AVX2)"; K.vl = 8; }
    else { K.gemm = gemm_sse; K.gemm1 = gemm1_sse; K.win = wino_in_sse; K.wout = wino_out_sse; K.name = "processor (SSE2)"; K.vl = 4; }
}
#define UP(x, m) (((x) + (m) - 1) / (m) * (m))
static bool use_wino(const Op *o) { return o->k == 3 && o->stride == 1 && o->ci % 16 == 0 && o->co % 16 == 0; }

typedef struct { Op *o; } PackJob;
static void pack_op(void *c, int i) {
    Net *n = c;
    Op *o = &n->v[i];
    if (o->kind != OP_CONV || o->packed) return;
    int NR = 2 * K.vl, ci = o->ci, co = o->co, panels = UP(co, NR) / NR;
    if (use_wino(o)) {                                            /* [36][panel][ci][NR] */
        static const double G[6][3] = { {.25,0,0}, {-1./6,-1./6,-1./6}, {-1./6,1./6,-1./6}, {1./24,1./12,1./6}, {1./24,-1./12,1./6}, {0,0,1} };
        float *u = mem((size_t)36 * (size_t)panels * (size_t)ci * (size_t)NR * 4);
        for (int a = 0; a < ci; a++) for (int b = 0; b < co; b++) {
            double t[6][3];
            for (int r = 0; r < 6; r++) for (int x = 0; x < 3; x++) { t[r][x] = 0; for (int y = 0; y < 3; y++) t[r][x] += G[r][y] * o->w[((size_t)(y * 3 + x) * (size_t)ci + (size_t)a) * (size_t)co + (size_t)b]; }
            for (int r = 0; r < 6; r++) for (int q = 0; q < 6; q++) {
                double v = 0; for (int x = 0; x < 3; x++) v += t[r][x] * G[q][x];
                u[(((size_t)(r * 6 + q) * (size_t)panels + (size_t)(b / NR)) * (size_t)ci + (size_t)a) * (size_t)NR + (size_t)(b % NR)] = (float)v;
            }
        }
        o->packed = u;
    } else {                                                      /* [panel][k*k*ci][NR] */
        int terms = o->k * o->k * ci;
        float *u = mem((size_t)panels * (size_t)terms * (size_t)NR * 4);
        for (int t = 0; t < terms; t++) for (int b = 0; b < co; b++) u[((size_t)(b / NR) * (size_t)terms + (size_t)t) * (size_t)NR + (size_t)(b % NR)] = o->w[(size_t)t * (size_t)co + (size_t)b];
        o->packed = u;
    }
}

typedef struct { const Op *o; const float *x, *y; float *out; int h, w, H, W, first, count; } Run;   /* h, w: input size; H, W: output size */
static int mirror(int i, int n) { if (n == 1) return 0; while (i < 0 || i >= n) i = i < 0 ? -i : 2 * n - 2 - i; return i; }

/* row `y` of the input with p pixels of padding left and right (y may lie outside) */
static const float *padded_row(const Run *r, int y, int p, float *buf) {
    int c = r->o->ci;
    size_t row = (size_t)r->w * (size_t)c;
    if (y < 0 || y >= r->h) { if (!r->o->mirror) { memset(buf, 0, (row + 2 * (size_t)p * (size_t)c) * 4); return buf; } y = mirror(y, r->h); }
    const float *s = r->x + (size_t)y * row;
    memcpy(buf + p * c, s, row * 4);
    for (int i = 1; i <= p; i++) {
        if (r->o->mirror) { memcpy(buf + (p - i) * c, s + mirror(-i, r->w) * c, (size_t)c * 4); memcpy(buf + (p + r->w - 1 + i) * c, s + mirror(r->w - 1 + i, r->w) * c, (size_t)c * 4); }
        else { memset(buf + (p - i) * c, 0, (size_t)c * 4); memset(buf + (p + r->w - 1 + i) * c, 0, (size_t)c * 4); }
    }
    return buf;
}
static void relu_bias(float *v, int n, int c, const float *b, bool relu) {
    for (int i = 0; i < n; i++, v += c) if (relu) for (int j = 0; j < c; j++) { float x = v[j] + b[j]; v[j] = x > 0 ? x : 0; } else for (int j = 0; j < c; j++) v[j] += b[j];
}
static void conv_rows(void *ctx, int job) {                        /* one output row */
    const Run *r = ctx;
    const Op *o = r->o;
    int NR = 2 * K.vl, k = o->k, p = k / 2, ci = o->ci, co = o->co, terms = k * k * ci, panels = UP(co, NR) / NR, T = 48;
    if (k == 1 && o->stride == 1) {                                /* straight from the input */
        float *tmp = NEW_RAW(float, T * NR);
        const float *x = r->x + (size_t)job * (size_t)r->w * (size_t)ci;
        float *out = r->out + (size_t)job * (size_t)r->W * (size_t)co;
        for (int x0 = 0; x0 < r->W; x0 += T) {
            int m = MIN(T, r->W - x0);
            for (int q = 0; q < panels; q++) {
                K.gemm(m, ci, x + x0 * ci, ci, (float *)o->packed + (size_t)q * (size_t)terms * (size_t)NR, tmp, NR, false);
                int nc = MIN(NR, co - q * NR);
                for (int i = 0; i < m; i++) memcpy(out + (x0 + i) * co + q * NR, tmp + i * NR, (size_t)nc * 4);
            }
        }
        relu_bias(out, r->W, co, o->b, o->relu);
        mem_free(tmp);
        return;
    }
    size_t row = (size_t)(r->w + 2 * p) * (size_t)ci;
    float *rows = NEW_RAW(float, row * (size_t)k), *A = NEW_RAW(float, (size_t)T * (size_t)terms), *tmp = NEW_RAW(float, T * NR);
    for (int i = 0; i < k; i++) padded_row(r, job * o->stride - p + i, p, rows + (size_t)i * row);
    float *out = r->out + (size_t)job * (size_t)r->W * (size_t)co;
    for (int x0 = 0; x0 < r->W; x0 += T) {
        int m = MIN(T, r->W - x0);
        for (int i = 0; i < m; i++) for (int y = 0; y < k; y++)
            memcpy(A + (size_t)i * (size_t)terms + y * k * ci, rows + (size_t)y * row + (x0 + i) * o->stride * ci, (size_t)(k * ci) * 4);
        for (int q = 0; q < panels; q++) {
            K.gemm(m, terms, A, terms, (float *)o->packed + (size_t)q * (size_t)terms * (size_t)NR, tmp, NR, false);
            int nc = MIN(NR, co - q * NR);
            for (int i = 0; i < m; i++) memcpy(out + (x0 + i) * co + q * NR, tmp + i * NR, (size_t)nc * 4);
        }
    }
    relu_bias(out, r->W, co, o->b, o->relu);
    mem_free(rows); mem_free(A); mem_free(tmp);
}
static void wino_rows(void *ctx, int job) {                        /* four output rows */
    const Run *r = ctx;
    const Op *o = r->o;
    int NR = 2 * K.vl, ci = o->ci, co = o->co, cop = UP(co, NR), panels = cop / NR, T = 24, y0 = job * 4;
    int nx = (r->W + 3) / 4;
    size_t row = (size_t)(nx * 4 + 2) * (size_t)ci, need = (size_t)(r->w + 2) * (size_t)ci;
    float *rows = NEW(float, row * 6), *in = NEW_RAW(float, (size_t)36 * (size_t)T * (size_t)ci), *mid = NEW_RAW(float, (size_t)36 * (size_t)T * (size_t)cop);
    float *bias = NEW(float, cop), *px = NEW_RAW(float, 16 * cop);
    memcpy(bias, o->b, (size_t)co * 4);
    (void)need;
    for (int i = 0; i < 6; i++) if (y0 - 1 + i <= r->h) padded_row(r, y0 - 1 + i, 1, rows + (size_t)i * row);
    for (int t0 = 0; t0 < nx; t0 += T) {
        int m = MIN(T, nx - t0);
        for (int t = 0; t < m; t++) {
            const float *p[6];
            for (int i = 0; i < 6; i++) p[i] = rows + (size_t)i * row + (t0 + t) * 4 * ci;
            K.win(p, ci, in + t * ci, (size_t)T * (size_t)ci);
        }
        for (int f = 0; f < 36; f++) for (int q = 0; q < panels; q++)
            K.gemm(m, ci, in + (size_t)f * (size_t)T * (size_t)ci, ci, (float *)o->packed + ((size_t)f * (size_t)panels + (size_t)q) * (size_t)ci * (size_t)NR,
                   mid + (size_t)f * (size_t)T * (size_t)cop + q * NR, cop, false);
        for (int t = 0; t < m; t++) {
            int x0 = (t0 + t) * 4;
            if (cop == co && x0 + 4 <= r->W && y0 + 4 <= r->H)
                K.wout(mid + t * cop, (size_t)T * (size_t)cop, co, bias, o->relu, r->out + ((size_t)y0 * (size_t)r->W + (size_t)x0) * (size_t)co, (size_t)r->W * (size_t)co);
            else {
                K.wout(mid + t * cop, (size_t)T * (size_t)cop, cop, bias, o->relu, px, 4 * (size_t)cop);
                for (int y = 0; y < 4 && y0 + y < r->H; y++) for (int x = 0; x < 4 && x0 + x < r->W; x++)
                    memcpy(r->out + ((size_t)(y0 + y) * (size_t)r->W + (size_t)(x0 + x)) * (size_t)co, px + (y * 4 + x) * cop, (size_t)co * 4);
            }
        }
    }
    mem_free(rows); mem_free(in); mem_free(mid); mem_free(bias); mem_free(px);
}
static void simple_rows(void *ctx, int y) {                        /* one output row of everything else */
    const Run *r = ctx;
    const Op *o = r->o;
    int ci = o->ci, co = o->co, W = r->W;
    float *out = r->out + (size_t)y * (size_t)W * (size_t)co;
    const float *x = r->x + (size_t)y * (size_t)W * (size_t)ci;
    switch (o->kind) {
    case OP_AFFINE:
        for (int i = 0; i < W; i++, x += ci, out += ci) if (o->relu) for (int c = 0; c < ci; c++) { float v = x[c] * o->w[c] + o->b[c]; out[c] = v > 0 ? v : 0; } else for (int c = 0; c < ci; c++) out[c] = x[c] * o->w[c] + o->b[c];
        break;
    case OP_ADD: {
        const float *b = r->y + (size_t)y * (size_t)W * (size_t)ci;
        if (o->relu) for (int i = 0; i < W * ci; i++) { float v = x[i] + b[i]; out[i] = v > 0 ? v : 0; } else for (int i = 0; i < W * ci; i++) out[i] = x[i] + b[i];
        break;
    }
    case OP_ADD_VECTOR: for (int i = 0; i < W; i++, x += ci, out += ci) for (int c = 0; c < ci; c++) out[c] = x[c] + r->y[c]; break;
    case OP_CONCAT: {
        int c2 = co - ci;
        const float *b = r->y + (size_t)y * (size_t)W * (size_t)c2;
        for (int i = 0; i < W; i++) { memcpy(out + i * co, x + i * ci, (size_t)ci * 4); memcpy(out + i * co + ci, b + i * c2, (size_t)c2 * 4); }
        break;
    }
    case OP_UP2: {
        const float *s = r->x + (size_t)(y / 2) * (size_t)r->w * (size_t)ci;
        for (int i = 0; i < W; i++) memcpy(out + i * ci, s + i / 2 * ci, (size_t)ci * 4);
        break;
    }
    case OP_BILINEAR2: {
        float fy = MAX((float)y * .5f - .25f, 0), wy = fy - (float)(int)fy;
        int y0 = (int)fy, y1 = MIN(y0 + 1, r->h - 1);
        for (int i = 0; i < W; i++) {
            float fx = MAX((float)i * .5f - .25f, 0), wx = fx - (float)(int)fx;
            int x0 = (int)fx, x1 = MIN(x0 + 1, r->w - 1);
            const float *a = r->x + (size_t)y0 * (size_t)r->w * (size_t)ci, *b = r->x + (size_t)y1 * (size_t)r->w * (size_t)ci;
            for (int c = 0; c < ci; c++) out[i * ci + c] = (1 - wy) * ((1 - wx) * a[x0 * ci + c] + wx * a[x1 * ci + c]) + wy * ((1 - wx) * b[x0 * ci + c] + wx * b[x1 * ci + c]);
        }
        break;
    }
    case OP_MAXPOOL: {
        int p = o->k == 3 ? 1 : 0;
        for (int i = 0; i < W; i++) {
            float *q = out + i * ci;
            for (int c = 0; c < ci; c++) q[c] = -INFINITY;
            for (int dy = 0; dy < o->k; dy++) for (int dx = 0; dx < o->k; dx++) {
                int yy = y * 2 - p + dy, xx = i * 2 - p + dx;
                if (yy < 0 || yy >= r->h || xx < 0 || xx >= r->w) continue;
                const float *s = r->x + ((size_t)yy * (size_t)r->w + (size_t)xx) * (size_t)ci;
                for (int c = 0; c < ci; c++) q[c] = s[c] > q[c] ? s[c] : q[c];
            }
        }
        break;
    }
    default: break;
    }
}
/* One output row, in all channels, of the operations on stacks, written plainly: only for checking the card (glint.c
   has the fast version). */
static void stack_rows(void *ctx, int job) {
    const Run *r = ctx;
    const Op *o = r->o;
    int ci = o->ci, co = o->co, D = o->kind == OP_POOL3 ? o->planes / 2 : o->planes, R = r->H / D, z = job / R, y = job % R;
    size_t in = (size_t)r->h * (size_t)r->w, w = (size_t)r->w;                      /* values per channel, per row */
    for (int c = 0; c < co; c++) {
        float *out = r->out + ((size_t)c * (size_t)r->H + (size_t)job) * (size_t)r->W;
        for (int x = 0; x < r->W; x++) {
            float v = 0;
            if (o->kind == OP_CONV3) {
                for (int t = 0; t < 27; t++) {
                    int zz = z + t / 9 - 1, yy = y + t / 3 % 3 - 1, xx = x + t % 3 - 1;
                    if (zz < 0 || zz >= D || yy < 0 || yy >= R || xx < 0 || xx >= r->w) continue;
                    for (int i = 0; i < ci; i++) v += r->x[(size_t)i * in + (size_t)(zz * R + yy) * w + (size_t)xx] * o->w[((size_t)t * (size_t)ci + (size_t)i) * (size_t)co + (size_t)c];
                }
                v += o->b[c];
                if (o->relu && !(v > 0)) v = 0;
            } else if (o->kind == OP_POOL3) {
                int rows = r->h / o->planes;
                v = -INFINITY;
                for (int t = 0; t < 8; t++) v = MAX(v, r->x[(size_t)c * in + (size_t)((2 * z + t / 4) * rows + 2 * y + t / 2 % 2) * w + (size_t)(2 * x + t % 2)]);
            } else if (o->kind == OP_JOIN3) {
                int rows = r->h / (D / 2), yy = y + o->cut[0], xx = x + o->cut[1];
                v = c < ci ? r->x[(size_t)c * in + (size_t)(z / 2 * rows + yy / 2) * w + (size_t)(xx / 2)] : r->y[(size_t)(c - ci) * (size_t)(D * 2 * rows) * 2 * w + (size_t)(z * 2 * rows + yy) * 2 * w + (size_t)xx];
            } else {
                for (int i = 0; i < ci; i++) v += r->x[(size_t)i * in + (size_t)job * w + (size_t)x] * o->w[i];
                v += o->b[0];
            }
            out[x] = v;
        }
    }
}
static void run_op(const Op *o, const float *x, const float *y, float *out, int h, int w, int H, int W) {      /* one image */
    Run r = { o, x, y, out, h, w, H, W, 0, 0 };
    int ci = o->ci;
    switch (o->kind) {
    case OP_CONV: if (use_wino(o)) parallel_for((H + 3) / 4, wino_rows, &r); else parallel_for(H, conv_rows, &r); break;
    case OP_MEAN: {
        double s[1024] = {0}, q = 0;
        float line[1024];
        for (int i = 0; i < h; i++) {
            memset(line, 0, sizeof(float) * (size_t)ci);
            for (int j = 0; j < w; j++, x += ci) for (int c = 0; c < ci; c++) line[c] += x[c];
            for (int c = 0; c < ci; c++) s[c] += line[c];
        }
        for (int c = 0; c < ci; c++) { s[c] /= (double)h * w; q += s[c] * s[c]; }
        for (int c = 0; c < ci; c++) out[c] = (float)(o->relu ? s[c] / sqrt(q) : s[c]);
        break;
    }
    case OP_LINEAR: for (int a = 0; a < o->co; a++) { double v = o->b[a]; for (int c = 0; c < ci; c++) v += (double)o->w[a * ci + c] * x[c]; out[a] = (float)v; } break;
    case OP_CONV3: case OP_POOL3: case OP_JOIN3: case OP_SUM3: parallel_for(H, stack_rows, &r); break;
    default: parallel_for(H, simple_rows, &r);
    }
}
void nn_out_size(const Op *o, int h, int w, int *H, int *W) {
    switch (o->kind) {
    case OP_CONV: *H = (h - 1) / o->stride + 1; *W = (w - 1) / o->stride + 1; break;
    case OP_MAXPOOL: *H = o->k == 3 ? (h - 1) / 2 + 1 : h / 2; *W = o->k == 3 ? (w - 1) / 2 + 1 : w / 2; break;
    case OP_UP2: case OP_BILINEAR2: *H = 2 * h; *W = 2 * w; break;
    case OP_MEAN: case OP_LINEAR: *H = *W = 1; break;
    case OP_POOL3: *H = o->planes / 2 * (h / o->planes / 2); *W = w / 2; break;
    case OP_JOIN3: *H = o->planes * o->cut[2]; *W = o->cut[3]; break;
    default: *H = h; *W = w;
    }
}
/* the last operation that reads every map (outputs: never freed) */
void nn_last_use(const Net *n, int last[256]) {
    for (int i = 0; i < n->maps; i++) last[i] = -1;
    for (int i = 0; i < n->n; i++) { last[n->v[i].in] = i; if (n->v[i].in2 >= 0) last[n->v[i].in2] = i; }
    for (int i = 0; i < n->n_out; i++) last[n->outputs[i]] = 1 << 30;
}
typedef struct { Net *net; const float *input; int h, w; Map *out; bool cancel; } Batch;
static void run_image(void *ctx, int image) {
    Batch *b = ctx;
    Net *n = b->net;
    float *map[256] = {0};
    int h[256], w[256], last[256];
    nn_last_use(n, last);
    map[0] = (float *)b->input + (size_t)image * (size_t)b->h * (size_t)b->w * (size_t)n->channels[0];
    h[0] = b->h; w[0] = b->w;
    for (int i = 0; i < n->n; i++) {
        const Op *o = &n->v[i];
        if (cancel_requested) fail("stopped");
        nn_out_size(o, h[o->in], w[o->in], &h[o->out], &w[o->out]);
        size_t size = (size_t)h[o->out] * (size_t)w[o->out] * (size_t)o->co;
        /* element-wise operations overwrite their input when nobody needs it any more */
        bool same = (o->kind == OP_AFFINE || o->kind == OP_ADD || o->kind == OP_ADD_VECTOR) && last[o->in] == i && o->in != 0;
        map[o->out] = same ? map[o->in] : NEW_RAW(float, size);
        run_op(o, map[o->in], o->in2 >= 0 ? map[o->in2] : NULL, map[o->out], h[o->in], w[o->in], h[o->out], w[o->out]);
        if (same) map[o->in] = NULL;
        else if (last[o->in] == i && o->in) { mem_free(map[o->in]); map[o->in] = NULL; }
        if (o->in2 > 0 && last[o->in2] == i && map[o->in2]) { mem_free(map[o->in2]); map[o->in2] = NULL; }
    }
    for (int i = 0; i < n->n_out; i++) {
        int m = n->outputs[i];
        size_t size = (size_t)h[m] * (size_t)w[m] * (size_t)n->channels[m];
        memcpy(b->out[i].v + (size_t)image * size, map[m], size * 4);
        mem_free(map[m]);
    }
}
void nn_run_cpu(Net *n, const float *input, int count, int h, int w, Map *out) {
    pick();
    parallel_for(n->n, pack_op, n);
    int hh[256], ww[256];
    hh[0] = h; ww[0] = w;
    for (int i = 0; i < n->n; i++) nn_out_size(&n->v[i], hh[n->v[i].in], ww[n->v[i].in], &hh[n->v[i].out], &ww[n->v[i].out]);
    for (int i = 0; i < n->n_out; i++) { int m = n->outputs[i]; out[i] = (Map){ NEW_RAW(float, (size_t)count * (size_t)hh[m] * (size_t)ww[m] * (size_t)n->channels[m]), count, hh[m], ww[m], n->channels[m] }; }
    Batch b = { n, input, h, w, out, false };
    if (count == 1) run_image(&b, 0); else parallel_for(count, run_image, &b);
}
void nn_run(Net *n, const float *input, int count, int h, int w, Map *out) {
    if (cuda_on() && cuda_run(n, input, count, h, w, out)) return;
    nn_run_cpu(n, input, count, h, w, out);
}
const NnKernels *nn_kernels(void) { pick(); return &K; }
const char *nn_backend(void) { pick(); return cuda_on() ? cuda_name() : K.name; }
