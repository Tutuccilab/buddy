/* cuda_kernels.c - the operations of nn.h as programs for an NVIDIA card. This file is not part of the program itself:
   tools/make_ptx.sh compiles it with clang to PTX text (src/cuda_ptx.c), which the graphics driver turns into code for
   the card. The tests compile the same file for the processor (tests/cuda_emu.c, CUDA_EMU) to check it without a card.

   Nothing from the C library may be used here. Feature maps are float, image x row x column x channel, as in nn.c.
   Every result must be the same as that of nn.c: the comments there say what the operations mean. */
#include "cuda_kernels.h"

/* compiled as part of the program (all .c files of src) this file is empty */
#if defined(__NVPTX__) || defined(CUDA_EMU)
#ifdef CUDA_EMU
extern __thread unsigned emu_tid_x, emu_ntid_x, emu_ctaid_x, emu_ctaid_y;
#define KERNEL
#define THREAD_X ((int)(emu_ctaid_x * emu_ntid_x + emu_tid_x))
#define BLOCK_Y ((int)emu_ctaid_y)
#else
#define KERNEL __attribute__((nvptx_kernel))
#define THREAD_X ((int)(__nvvm_read_ptx_sreg_ctaid_x() * __nvvm_read_ptx_sreg_ntid_x() + __nvvm_read_ptx_sreg_tid_x()))
#define BLOCK_Y ((int)__nvvm_read_ptx_sreg_ctaid_y())
#endif

typedef long long i64;
#define UNUSED(v) (void)(v)
#define UNUSED6(a, b, c, d, e, f) (void)(a), (void)(b), (void)(c), (void)(d), (void)(e), (void)(f)
/* the number of this thread in its image, and the image */
#define INDEX int idx = first + THREAD_X; i64 img = (i64)image + BLOCK_Y

static inline __attribute__((always_inline)) int mirror(int i, int n) {
    if (n == 1) return 0;
    while (i < 0 || i >= n) i = i < 0 ? -i : 2 * n - 2 - i;
    return i;
}

/* out = x * wt + b per channel. One thread per value. out may be x. */
KERNEL void k_affine(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, h, w, co, k, stride);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    i64 at = img * H * W * ci + idx;
    int c = idx % ci;
    float v = x[at] * wt[c] + b[c];
    out[at] = (flags & CUDA_RELU) && !(v > 0) ? 0 : v;
}

/* out = x + y. One thread per value. out may be x or y. */
KERNEL void k_add(CUDA_PARAMS) {
    INDEX;
    UNUSED6(wt, b, h, w, co, k); UNUSED(stride);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    i64 at = img * H * W * ci + idx;
    float v = x[at] + y[at];
    out[at] = (flags & CUDA_RELU) && !(v > 0) ? 0 : v;
}

/* out = x + y, y one value per channel and image. One thread per value. out may be x. */
KERNEL void k_add_vector(CUDA_PARAMS) {
    INDEX;
    UNUSED6(wt, b, h, w, co, k); UNUSED(stride); UNUSED(flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    i64 at = img * H * W * ci + idx;
    out[at] = x[at] + y[img * ci + idx % ci];
}

/* channels of x (ci), then those of y (co - ci). One thread per value of the output. */
KERNEL void k_concat(CUDA_PARAMS) {
    INDEX;
    UNUSED6(wt, b, h, w, k, stride); UNUSED(flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * co) return;
    int c = idx % co, c2 = co - ci;
    i64 p = idx / co;
    out[img * H * W * co + idx] = c < ci ? x[(img * H * W + p) * ci + c] : y[(img * H * W + p) * c2 + (c - ci)];
}

/* k x k maximum, stride 2, padding 1 for k = 3 and none otherwise. One thread per value of the output. */
KERNEL void k_maxpool(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, co, stride, flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    int c = idx % ci, px = idx / ci % W, py = idx / ci / W, p = k == 3 ? 1 : 0;
    const float *s = x + img * h * w * ci;
    float m = -__builtin_inff();
    for (int dy = 0; dy < k; dy++) for (int dx = 0; dx < k; dx++) {
        int yy = py * 2 - p + dy, xx = px * 2 - p + dx;
        if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
        float v = s[((i64)yy * w + xx) * ci + c];
        m = v > m ? v : m;
    }
    out[img * H * W * ci + idx] = m;
}

/* every pixel becomes 2 x 2. One thread per value of the output. */
KERNEL void k_up2(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, co, k, stride); UNUSED(flags); UNUSED(h);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    int c = idx % ci, px = idx / ci % W, py = idx / ci / W;
    out[img * H * W * ci + idx] = x[img * h * w * ci + ((i64)(py / 2) * w + px / 2) * ci + c];
}

/* enlarged 2x, bilinear, pixel centres aligned. One thread per value of the output. */
KERNEL void k_bilinear2(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, co, k, stride); UNUSED(flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    int c = idx % ci, px = idx / ci % W, py = idx / ci / W;
    float fy = (float)py * .5f - .25f, fx = (float)px * .5f - .25f;
    if (fy < 0) fy = 0;
    if (fx < 0) fx = 0;
    int y0 = (int)fy, x0 = (int)fx, y1 = y0 + 1 < h ? y0 + 1 : h - 1, x1 = x0 + 1 < w ? x0 + 1 : w - 1;
    float wy = fy - (float)y0, wx = fx - (float)x0;
    const float *s = x + img * h * w * ci + c, *r0 = s + (i64)y0 * w * ci, *r1 = s + (i64)y1 * w * ci;
    out[img * H * W * ci + idx] = (1 - wy) * ((1 - wx) * r0[(i64)x0 * ci] + wx * r0[(i64)x1 * ci]) + wy * ((1 - wx) * r1[(i64)x0 * ci] + wx * r1[(i64)x1 * ci]);
}

/* the average over the image. One thread per channel. */
KERNEL void k_mean(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, H, W, co); UNUSED(k); UNUSED(stride); UNUSED(flags);
    if (idx < 0 || idx >= ci) return;
    const float *s = x + img * h * w * ci + idx;
    double sum = 0;
    for (int i = 0; i < h; i++) {
        float line = 0;
        for (int j = 0; j < w; j++) line += s[((i64)i * w + j) * ci];
        sum += line;
    }
    out[img * ci + idx] = (float)(sum / ((double)h * w));
}

/* a vector (one value per channel) scaled to length 1. One thread per channel. out must not be x. */
KERNEL void k_unit(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, h, w, H); UNUSED(W); UNUSED(co); UNUSED(k); UNUSED(stride); UNUSED(flags);
    if (idx < 0 || idx >= ci) return;
    const float *s = x + img * ci;
    double q = 0;
    for (int c = 0; c < ci; c++) q += (double)s[c] * s[c];
    out[img * ci + idx] = (float)(s[idx] / __builtin_sqrt(q));
}

/* out = wt x + b on a 1 x 1 map, wt[co][ci]. One thread per output channel. */
KERNEL void k_linear(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, h, w, H, W, k); UNUSED(stride); UNUSED(flags);
    if (idx < 0 || idx >= co) return;
    const float *s = x + img * ci, *m = wt + (i64)idx * ci;
    double v = b[idx];
    for (int c = 0; c < ci; c++) v += (double)m[c] * s[c];
    out[img * co + idx] = (float)v;
}

/* k x k convolution with stride, padding k / 2 (zero or mirrored), bias and relu.

   One thread computes 2 x 2 neighbouring pixels of the output for G neighbouring output channels: 4 G sums that stay
   in registers, so that every value it loads is used several times. There are four variants of the same sums, with
   the same result; which one is the fastest depends on the card (buddy --gpu-timing measures them):

     k_conv, k_conv16      G = 8 or 16. Thread number = (tile of 2 x 2 pixels) * groups + group of channels: threads
                           next to each other read the same input and neighbouring weights.
     k_conv_g, k_conv16_g  thread number = group * tiles + tile: threads next to each other read the same weights and
                           neighbouring input.

   wt is [k][k][ci][cop], cop = co rounded up to a multiple of CUDA_COPAD, the added weights 0 (cuda.c lays it out so).
   At the right and lower edge of an odd-sized output the tile hangs over: those pixels are computed like their
   neighbour and not stored. */
#define CONV_KERNEL(name, G, BY_GROUP) \
KERNEL void name(CUDA_PARAMS) { \
    INDEX; \
    UNUSED(y); \
    int cop = (co + CUDA_COPAD - 1) / CUDA_COPAD * CUDA_COPAD, groups = cop / G, TW = (W + 1) / 2, TH = (H + 1) / 2; \
    if (idx < 0 || (i64)idx >= (i64)TH * TW * groups) return; \
    int g = BY_GROUP ? idx / (TH * TW) : idx % groups, tile = BY_GROUP ? idx % (TH * TW) : idx / groups, tx = tile % TW, ty = tile / TW, p = k / 2; \
    if (g * G >= co) return;                                   /* a group of added channels only */ \
    int oy[2] = { ty * 2, ty * 2 + 1 < H ? ty * 2 + 1 : H - 1 }, ox[2] = { tx * 2, tx * 2 + 1 < W ? tx * 2 + 1 : W - 1 }; \
    const float *xin = x + img * h * w * ci; \
    float a[4][G]; \
    for (int j = 0; j < 4; j++) for (int q = 0; q < G; q++) a[j][q] = 0; \
    for (int ky = 0; ky < k; ky++) { \
        int iy[2], vy[2]; \
        for (int r = 0; r < 2; r++) { \
            int v = oy[r] * stride - p + ky; \
            if (flags & CUDA_MIRROR) v = mirror(v, h); \
            vy[r] = v >= 0 && v < h; \
            iy[r] = vy[r] ? v : 0; \
        } \
        for (int kx = 0; kx < k; kx++) { \
            const float *s[4]; \
            int ok[4]; \
            for (int r = 0; r < 2; r++) for (int e = 0; e < 2; e++) { \
                int v = ox[e] * stride - p + kx; \
                if (flags & CUDA_MIRROR) v = mirror(v, w); \
                int vx = v >= 0 && v < w; \
                ok[r * 2 + e] = vy[r] && vx; \
                s[r * 2 + e] = xin + ((i64)iy[r] * w + (vx ? v : 0)) * ci; \
            } \
            const float *m = wt + (i64)(ky * k + kx) * ci * cop + g * G; \
            if (ok[0] && ok[1] && ok[2] && ok[3]) { \
                for (int c = 0; c < ci; c++, m += cop) { \
                    float v0 = s[0][c], v1 = s[1][c], v2 = s[2][c], v3 = s[3][c]; \
                    for (int q = 0; q < G; q++) { float f = m[q]; a[0][q] += v0 * f; a[1][q] += v1 * f; a[2][q] += v2 * f; a[3][q] += v3 * f; } \
                } \
            } else {                                               /* at the border: pixels outside count as 0 */ \
                for (int c = 0; c < ci; c++, m += cop) { \
                    float v0 = ok[0] ? s[0][c] : 0, v1 = ok[1] ? s[1][c] : 0, v2 = ok[2] ? s[2][c] : 0, v3 = ok[3] ? s[3][c] : 0; \
                    for (int q = 0; q < G; q++) { float f = m[q]; a[0][q] += v0 * f; a[1][q] += v1 * f; a[2][q] += v2 * f; a[3][q] += v3 * f; } \
                } \
            } \
        } \
    } \
    float *o = out + img * H * W * co; \
    CONV_STORE(G, 0, 0, 0) CONV_STORE(G, 1, 0, 1) CONV_STORE(G, 2, 1, 0) CONV_STORE(G, 3, 1, 1) \
}
#define CONV_STORE(G, j, r, e) \
    if (ty * 2 + r < H && tx * 2 + e < W) { \
        float *d = o + ((i64)(ty * 2 + r) * W + (tx * 2 + e)) * co + g * G; \
        for (int q = 0; q < G && g * G + q < co; q++) { float v = a[j][q] + b[g * G + q]; d[q] = (flags & CUDA_RELU) && !(v > 0) ? 0 : v; } \
    }
CONV_KERNEL(k_conv, 8, 0)
CONV_KERNEL(k_conv_g, 8, 1)
CONV_KERNEL(k_conv16, 16, 0)
CONV_KERNEL(k_conv16_g, 16, 1)
/* ================================================================================== stacks (Glint)
   A stack is one image with its planes below each other: h = planes x rows, stride = the number of planes. It is
   stored channel by channel, image x channel x row x column, so that neighbouring threads read neighbouring values.

   The 3 x 3 x 3 convolution (zeros around the stack, bias, relu) is done as in glint.c: Winograd in rows and columns
   (tiles of 4 x 4 pixels, 36 values each), the three planes as three times as many channels. Three kernels, one image
   at a time, with two maps in between, both [36][plane][channel][tile]. This takes a quarter of the multiplications,
   and nearly all reading is in order, which counts more: the card waits for memory, not for its arithmetic. */
#define STACK \
    int D = stride, R = h / D, nx = (w + 3) / 4, nt = nx * ((R + 3) / 4), np = (nt + CUDA_TILES - 1) / CUDA_TILES * CUDA_TILES; \
    int cop = (co + CUDA_COPAD3 - 1) / CUDA_COPAD3 * CUDA_COPAD3; \
    UNUSED(D); UNUSED(R); UNUSED(nx); UNUSED(nt); UNUSED(np); UNUSED(cop)

static inline __attribute__((always_inline)) void wino_bt(const float x[6], float y[6]) {
    float a = x[4] - 4 * x[2], b = x[3] - 4 * x[1], c = x[4] - x[2], d = 2 * (x[3] - x[1]);
    y[0] = 4 * x[0] - 5 * x[2] + x[4]; y[1] = a + b; y[2] = a - b; y[3] = c + d; y[4] = c - d; y[5] = 4 * x[1] - 5 * x[3] + x[5];
}
static inline __attribute__((always_inline)) void wino_at(const float x[6], float y[4]) {
    float a = x[1] + x[2], b = x[3] + x[4], c = x[1] - x[2], d = x[3] - x[4];
    y[0] = x[0] + a + b; y[1] = c + 2 * d; y[2] = a + 4 * b; y[3] = c + 8 * d + x[5];
}
/* x: the stack, out: the 36 values. Thread number = (plane * ci + channel) * tiles + tile. */
KERNEL void k_wino_in(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, H, W, k); UNUSED(flags);
    STACK;
    if (idx < 0 || (i64)idx >= (i64)D * ci * np) return;
    int t = idx % np, c = idx / np % ci, z = idx / np / ci;
    if (t >= nt) return;
    int y0 = t / nx * 4 - 1, x0 = t % nx * 4 - 1;
    const float *s = x + ((img * ci + c) * h + z * R) * w;
    float m[6][6], v[6], q[6];
    for (int i = 0; i < 6; i++) {
        int yy = y0 + i, in = yy >= 0 && yy < R;
        const float *row = s + (i64)(in ? yy : 0) * w;
        for (int j = 0; j < 6; j++) { int xx = x0 + j; v[j] = in && xx >= 0 && xx < w ? row[xx] : 0; }
        wino_bt(v, m[i]);
    }
    i64 step = (i64)D * ci * np;
    for (int j = 0; j < 6; j++) {
        for (int i = 0; i < 6; i++) v[i] = m[i][j];
        wino_bt(v, q);
        for (int i = 0; i < 6; i++) out[(i * 6 + j) * step + idx] = q[i];
    }
}
/* x, out: the 36 values of the input and of the output (cop channels). wt: [36][group][ci][3 planes][CUDA_COPAD3].
   One thread: one of the 36 values, one tile, four planes, CUDA_COPAD3 output channels.
   Thread number = ((value * groups + group) * quarter planes + z / 4) * tiles + tile. */
KERNEL void k_wino_mul(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, b, H, W, k, flags); UNUSED(img);
    STACK;
    enum { G = CUDA_COPAD3 };
    int groups = cop / G, quarters = (D + 3) / 4;
    if (idx < 0 || (i64)idx >= (i64)36 * groups * quarters * np) return;
    int t = idx % np, z0 = idx / np % quarters * 4, fg = idx / np / quarters, f = fg / groups, g = fg % groups;
    if (t >= nt) return;
    const float *m = wt + (i64)fg * ci * 3 * G, *s = x + (i64)f * D * ci * np + t;
    int in[6];
    const float *p[6];
    for (int j = 0; j < 6; j++) { int z = z0 - 1 + j; in[j] = z >= 0 && z < D; p[j] = s + (i64)(in[j] ? z : 0) * ci * np; }
    float a[4][G];
    for (int j = 0; j < 4; j++) for (int q = 0; q < G; q++) a[j][q] = 0;
    for (int c = 0; c < ci; c++, m += 3 * G) {
        float v[6];
        for (int j = 0; j < 6; j++) v[j] = in[j] ? p[j][(i64)c * np] : 0;
        for (int d = 0; d < 3; d++) for (int q = 0; q < G; q++) { float e = m[d * G + q]; for (int j = 0; j < 4; j++) a[j][q] += v[j + d] * e; }
    }
    float *o = out + (i64)f * D * cop * np + t;
    for (int j = 0; j < 4; j++) if (z0 + j < D) for (int q = 0; q < G; q++) o[((i64)(z0 + j) * cop + g * G + q) * np] = a[j][q];
}
/* x: the 36 values of the output, out: the stack. Thread number = (plane * co + channel) * tiles + tile. */
KERNEL void k_wino_out(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, H, W, ci, k);
    STACK;
    if (idx < 0 || (i64)idx >= (i64)D * co * np) return;
    int t = idx % np, c = idx / np % co, z = idx / np / co;
    if (t >= nt) return;
    int y0 = t / nx * 4, x0 = t % nx * 4;
    const float *s = x + ((i64)z * cop + c) * np + t;
    i64 step = (i64)D * cop * np;
    float m[6][4], v[6], q[4], bias = b[c];
    for (int i = 0; i < 6; i++) { for (int j = 0; j < 6; j++) v[j] = s[(i * 6 + j) * step]; wino_at(v, m[i]); }
    float *o = out + ((img * co + c) * h + z * R + y0) * w + x0;
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < 6; i++) v[i] = m[i][j];
        wino_at(v, q);
        for (int i = 0; i < 4; i++) if (y0 + i < R && x0 + j < w) { float u = q[i] + bias; o[(i64)i * w + j] = (flags & CUDA_RELU) && !(u > 0) ? 0 : u; }
    }
}

/* 2 x 2 x 2 maximum. One thread per value of the output. */
KERNEL void k_pool3(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, wt, b, co, k, flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * ci) return;
    int R = h / stride, R2 = R / 2, px = idx % W, row = idx / W % H, c = idx / W / H, pz = row / R2, py = row % R2;
    const float *s = x + (img * ci + c) * h * w;
    float m = -__builtin_inff();
    for (int t = 0; t < 8; t++) {
        float v = s[(i64)((2 * pz + (t >> 2)) * R + 2 * py + (t >> 1 & 1)) * w + 2 * px + (t & 1)];
        m = v > m ? v : m;
    }
    out[img * H * W * ci + idx] = m;
}

/* x (ci channels) doubled in the three directions, then the channels of y (co - ci), which is twice as large as x in
   every direction; only the rows from k >> 16 and the columns from k & 65535 on. One thread per value of the output. */
KERNEL void k_join3(CUDA_PARAMS) {
    INDEX;
    UNUSED(wt); UNUSED(b); UNUSED(flags);
    if (idx < 0 || (i64)idx >= (i64)H * W * co) return;
    int R = H / stride, r = h / (stride / 2), px = idx % W + (k & 65535), row = idx / W % H, c = idx / W / H, pz = row / R, py = row % R + (k >> 16);
    out[img * H * W * co + idx] = c < ci ? x[((img * ci + c) * h + pz / 2 * r + py / 2) * w + px / 2]
                                         : y[((img * (co - ci) + (c - ci)) * stride * 2 * r + pz * 2 * r + py) * 2 * w + px];
}

/* the channels, weighted, and b[0]. One thread per pixel. */
KERNEL void k_sum3(CUDA_PARAMS) {
    INDEX;
    UNUSED6(y, H, W, co, k, stride); UNUSED(flags);
    i64 n = (i64)h * w;
    if (idx < 0 || (i64)idx >= n) return;
    const float *s = x + img * ci * n + idx;
    float v = b[0];
    for (int c = 0; c < ci; c++) v += s[c * n] * wt[c];
    out[img * n + idx] = v;
}
/* ================================================================================== filters of the spot detection
   These must give exactly the numbers of spots.c, bit for bit: doubles, the same sums in the same order, and a
   multiplication and an addition never merged into one operation (the pragma; the emulator of the tests is compiled
   with -ffp-contract=off). spots.c compares card and processor on a small stack before it trusts the card.

   Stacks are [planes][rows][w]. Row y of the grid is the plane, the threads count the pixels of a plane of the
   output (H rows). */
#ifndef CUDA_EMU
#pragma clang fp contract(off)
#endif
typedef unsigned short pix;
#define PLANE i64 z = (i64)image + BLOCK_Y; int at = first + THREAD_X

static inline __attribute__((always_inline)) int edge_at(int i, int n, int nearest) {
    if (nearest) return i < 0 ? 0 : i >= n ? n - 1 : i;
    int p = 2 * n;
    i %= p;
    if (i < 0) i += p;
    return i < n ? i : p - 1 - i;
}

/* 16-bit pixels as doubles between 0 and 1. x: pixels [planes][h][w], out: doubles of the same shape. */
KERNEL void k_s_double(CUDA_PARAMS) {
    PLANE;
    UNUSED6(y, wt, b, H, W, ci); UNUSED(co); UNUSED(k); UNUSED(stride); UNUSED(flags);
    if (at < 0 || (i64)at >= (i64)h * w) return;
    i64 i = z * h * w + at;
    ((double *)(void *)out)[i] = ((const pix *)(const void *)x)[i] * (1.0 / 65535);
}

/* One pass of a symmetric filter along one axis: the middle first, then the pairs of neighbours from the farthest to
   the nearest, as pass_z, pass_y and pass_x of spots.c.
   x: doubles [planes][h][w], out: doubles [planes][H][w]; row 0 of out is row `stride` of x, and row 0 of x is row
   `flags` of the whole image. wt: the 2 k + 1 weights. ci: the axis (0 z, 1 y, 2 x), W: the size of the whole image
   along it, co: 1 = edge pixels repeated, 0 = mirrored. */
KERNEL void k_s_pass(CUDA_PARAMS) {
    PLANE;
    UNUSED(y); UNUSED(b);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    int row = at / w + stride, col = at % w;
    const double *in = (const double *)(const void *)x, *wm = (const double *)(const void *)wt + k;
    i64 plane = (i64)h * w, here = z * plane + (i64)row * w + col;
    double v = in[here] * wm[0];
    for (int j = k; j >= 1; j--) {
        i64 m, q;
        if (ci == 0) { m = (i64)edge_at((int)z - j, W, co) * plane + (i64)row * w + col; q = (i64)edge_at((int)z + j, W, co) * plane + (i64)row * w + col; }
        else if (ci == 1) { m = z * plane + (i64)(edge_at(flags + row - j, W, co) - flags) * w + col; q = z * plane + (i64)(edge_at(flags + row + j, W, co) - flags) * w + col; }
        else { m = z * plane + (i64)row * w + edge_at(col - j, W, co); q = z * plane + (i64)row * w + edge_at(col + j, W, co); }
        v += (in[m] + in[q]) * wm[j];
    }
    ((double *)(void *)out)[z * H * w + at] = v;
}

/* out = x + y, doubles [planes][H][w]. out may be x. */
KERNEL void k_s_add(CUDA_PARAMS) {
    PLANE;
    UNUSED6(wt, b, h, W, ci, co); UNUSED(k); UNUSED(stride); UNUSED(flags);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    i64 i = z * H * w + at;
    ((double *)(void *)out)[i] = ((const double *)(const void *)x)[i] + ((const double *)(const void *)y)[i];
}

/* The background filter's last step. x: the filtered doubles [planes][H][w], y: the pixels [planes][h][w] (row 0 of
   x is row `stride` of y), out: pixels [planes][H][w] = pixel - filtered where the pixel is brighter, else 0. */
KERNEL void k_s_background(CUDA_PARAMS) {
    PLANE;
    UNUSED6(wt, b, W, ci, co, k); UNUSED(flags);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    double r = ((const double *)(const void *)x)[z * H * w + at];
    double f = r < 0 ? 0 : r > 1 ? 1 : r;
    pix g = (pix)__builtin_rint(f * 65535.0), p = ((const pix *)(const void *)y)[z * h * w + (i64)stride * w + at];
    ((pix *)(void *)out)[z * H * w + at] = p > g ? (pix)(p - g) : 0;
}

/* The LoG filter's last step: sign turned, negative values 0, back to 16 bits. x: doubles, out: pixels, [planes][H][w]. */
KERNEL void k_s_log(CUDA_PARAMS) {
    PLANE;
    UNUSED6(y, wt, b, h, W, ci); UNUSED(co); UNUSED(k); UNUSED(stride); UNUSED(flags);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    double f = -((const double *)(const void *)x)[z * H * w + at];
    if (!(f > 0)) f = 0;
    f = __builtin_rint(f * 65535.0);
    ((pix *)(void *)out)[z * H * w + at] = (pix)(f > 65535 ? 65535 : f);
}
/* The largest pixel within k pixels along one axis, edges mirrored (the maximum filter of the local maxima).
   x: pixels [planes][h][w], out: pixels [planes][H][w]; row 0 of out is row `stride` of x, and row 0 of x is row
   `flags` of the whole image. ci: the axis (0 z, 1 y), W: the size of the whole image along it. */
KERNEL void k_s_max(CUDA_PARAMS) {
    PLANE;
    UNUSED(y); UNUSED(wt); UNUSED(b); UNUSED(co);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    int row = at / w + stride, col = at % w;
    const pix *in = (const pix *)(const void *)x;
    i64 plane = (i64)h * w;
    pix m = in[z * plane + (i64)row * w + col];
    for (int j = -k; j <= k; j++) {
        if (!j) continue;
        pix v = ci == 0 ? in[(i64)edge_at((int)z + j, W, 0) * plane + (i64)row * w + col]
                        : in[z * plane + (i64)(edge_at(flags + row + j, W, 0) - flags) * w + col];
        m = v > m ? v : m;
    }
    ((pix *)(void *)out)[z * H * w + at] = m;
}

/* The last step of the local maxima: 1 where the pixel equals the largest within k pixels along x, else 0.
   x: pixels [planes][H][w] (after k_s_max along z and y), y: the unfiltered pixels [planes][h][w] (row 0 of x is row
   `stride` of y), out: bytes [planes][H][w]. */
KERNEL void k_s_peak(CUDA_PARAMS) {
    PLANE;
    UNUSED6(wt, b, W, ci, co, flags);
    if (at < 0 || (i64)at >= (i64)H * w) return;
    int col = at % w;
    const pix *in = (const pix *)(const void *)x + z * H * w + (i64)(at / w) * w;
    pix m = in[edge_at(col - k, w, 0)];
    for (int j = -k + 1; j <= k; j++) { pix v = in[edge_at(col + j, w, 0)]; m = v > m ? v : m; }
    ((unsigned char *)(void *)out)[z * H * w + at] = ((const pix *)(const void *)y)[z * h * w + (i64)stride * w + at] == m;
}
#else
typedef int cuda_kernels_not_used_here;
#endif
