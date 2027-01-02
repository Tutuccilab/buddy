/* spots.c - in-focus planes, background filter, LoG spot detection, automatic threshold and dense regions.
   Every step follows the Python version (Big-FISH, SciPy, scikit-image, NumPy) operation by operation: the same
   number types, the same order of additions. Do not "simplify" the sums here: the results are compared exactly. */
#include "spots.h"
#include "cuda_filter.h"
#include <math.h>
#include <stdlib.h>
#include <float.h>

/* a*b+c must stay two operations (no fused multiply-add), or the sums round differently than in NumPy */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static Table table_new(int rows, int cols)
{
    Table t = { NEW(i64, (size_t)MAX(rows, 1) * (size_t)cols), rows, cols };
    return t;
}

static void need_u16(Arr a, const char *what)
{
    if (a.type != U16) fail("%s: the stack must have 16-bit pixels", what);
    if (!a.p || a.d < 1 || a.h < 1 || a.w < 1) fail("%s: empty stack", what);
}

SpotSettings spot_defaults(void)
{
    SpotSettings s;
    memset(&s, 0, sizeof s);
    s.threshold = NAN;
    s.alpha = 0.5; s.beta = 2; s.gamma = 1;
    return s;
}

void spot_radius_px(const SpotSettings *s, double px[3])
{
    for (int i = 0; i < 3; i++) {
        if (!(s->scale[i] > 0) || !(s->spot_radius[i] > 0)) fail("spots: scale and spot_radius must be set (z, y, x in nm)");
        px[i] = s->spot_radius[i] / s->scale[i];
    }
}

/* ---- sums as NumPy makes them --------------------------------------------------------------------- */
/* np.sum adds neighbours in pairs (8 running sums per block of 128), which rounds differently than a plain loop */
static double pair_sum(const double *a, size_t n)
{
    if (n < 8) {
        double r = 0;
        for (size_t i = 0; i < n; i++) r += a[i];
        return r;
    }
    if (n <= 128) {
        double r[8];
        size_t i;
        for (i = 0; i < 8; i++) r[i] = a[i];
        for (i = 8; i < n - n % 8; i += 8) for (int j = 0; j < 8; j++) r[j] += a[i + (size_t)j];
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; i++) res += a[i];
        return res;
    }
    size_t half = n / 2;
    half -= half % 8;
    return pair_sum(a, half) + pair_sum(a + half, n - half);
}

static float pair_sum_f32(const float *a, size_t n)
{
    if (n < 8) {
        float r = 0;
        for (size_t i = 0; i < n; i++) r += a[i];
        return r;
    }
    if (n <= 128) {
        float r[8];
        size_t i;
        for (i = 0; i < 8; i++) r[i] = a[i];
        for (i = 8; i < n - n % 8; i += 8) for (int j = 0; j < 8; j++) r[j] += a[i + (size_t)j];
        float res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; i++) res += a[i];
        return res;
    }
    size_t half = n / 2;
    half -= half % 8;
    return pair_sum_f32(a, half) + pair_sum_f32(a + half, n - half);
}

/* np.sum of a whole array: pairs inside blocks of 8192 values, the blocks one after the other */
static double numpy_sum(const double *a, size_t n)
{
    double r = 0;
    for (size_t i = 0; i < n; i += 8192) r += pair_sum(a + i, MIN((size_t)8192, n - i));
    return r;
}

static float numpy_sum_f32(const float *a, size_t n)
{
    float r = 0;
    for (size_t i = 0; i < n; i += 8192) r += pair_sum_f32(a + i, MIN((size_t)8192, n - i));
    return r;
}

/* np.percentile between two sorted neighbours */
static double lerp_np(double a, double b, double t)
{
    double diff = b - a;
    return t >= 0.5 ? b - diff * (1 - t) : a + diff * t;
}

/* ---- gaussian filters ------------------------------------------------------------------------------ */
typedef struct { double *w; int r; } Weights;                 /* w[-r..r], w points at the middle */

static int edge_index(int i, int n, Edge e)
{
    if (e == EDGE_NEAREST) return CLAMP(i, 0, n - 1);
    int p = 2 * n;
    i %= p;
    if (i < 0) i += p;
    return i < n ? i : p - 1 - i;
}

/* scipy.ndimage._gaussian_kernel1d with truncate = 4 */
static Weights gauss_weights(double sigma, int order)
{
    Weights k;
    k.r = (int)(4.0 * sigma + 0.5);
    int n = 2 * k.r + 1;
    double *v = NEW(double, n), s2 = sigma * sigma;
    for (int i = 0; i < n; i++) { double x = i - k.r; v[i] = exp(-0.5 / s2 * (x * x)); }
    double sum = numpy_sum(v, (size_t)n);
    for (int i = 0; i < n; i++) v[i] = v[i] / sum;
    if (order == 2) {
        double q0 = 1 / -s2, q2 = q0 * q0;                        /* second derivative: (x^2 / s^4 - 1 / s^2) * phi */
        for (int i = 0; i < n; i++) { double x = i - k.r; v[i] = (x * x * q2 + q0) * v[i]; }
    } else if (order != 0) fail("gaussian filter: order %d is not supported", order);
    k.w = v + k.r;
    return k;
}

static void weights_free(Weights k) { if (k.w) mem_free(k.w - k.r); }

/* One pass along one axis, summed as scipy.ndimage.correlate1d does for a symmetric kernel:
   the middle first, then the pairs of neighbours from the farthest to the nearest. */
static void pass_z(const double *in, double *out, int d, size_t plane, Weights k, Edge e)
{
    enum { BLOCK = 1024 };                    /* a few pixels at a time, so that all taps work in the processor's cache */
    for (int z = 0; z < d; z++) for (size_t at = 0; at < plane; at += BLOCK) {
        size_t n = MIN((size_t)BLOCK, plane - at);
        double *o = out + (size_t)z * plane + at;
        const double *c = in + (size_t)z * plane + at;
        double k0 = k.w[0];
        for (size_t i = 0; i < n; i++) o[i] = c[i] * k0;
        for (int j = k.r; j >= 1; j--) {
            const double *a = in + (size_t)edge_index(z - j, d, e) * plane + at, *b = in + (size_t)edge_index(z + j, d, e) * plane + at;
            double kj = k.w[j];
            for (size_t i = 0; i < n; i++) o[i] += (a[i] + b[i]) * kj;
        }
    }
}

/* in holds the rows lo.. (in_rows of them) of an image of h rows, out the rows y0..y1-1 */
static void pass_y(const double *in, int lo, int in_rows, double *out, int y0, int y1, int d, int h, int w, Weights k, Edge e)
{
    size_t in_plane = (size_t)in_rows * (size_t)w, out_plane = (size_t)(y1 - y0) * (size_t)w;
    for (int z = 0; z < d; z++) for (int y = y0; y < y1; y++) {
        double *o = out + (size_t)z * out_plane + (size_t)(y - y0) * (size_t)w;
        const double *base = in + (size_t)z * in_plane, *c = base + (size_t)(y - lo) * (size_t)w;
        double k0 = k.w[0];
        for (int x = 0; x < w; x++) o[x] = c[x] * k0;
        for (int j = k.r; j >= 1; j--) {
            const double *a = base + (size_t)(edge_index(y - j, h, e) - lo) * (size_t)w;
            const double *b = base + (size_t)(edge_index(y + j, h, e) - lo) * (size_t)w;
            double kj = k.w[j];
            for (int x = 0; x < w; x++) o[x] += (a[x] + b[x]) * kj;
        }
    }
}

static void pass_x(const double *in, double *out, size_t rows, int w, Weights k, Edge e)
{
    double *line = NEW_RAW(double, (size_t)w + 2 * (size_t)k.r + 1), *l = line + k.r;
    for (size_t r = 0; r < rows; r++) {
        const double *c = in + r * (size_t)w;
        double *o = out + r * (size_t)w, k0 = k.w[0];
        memcpy(l, c, sizeof(double) * (size_t)w);
        for (int j = 1; j <= k.r; j++) { l[-j] = c[edge_index(-j, w, e)]; l[w - 1 + j] = c[edge_index(w - 1 + j, w, e)]; }
        for (int x = 0; x < w; x++) o[x] = l[x] * k0;
        for (int j = k.r; j >= 1; j--) {
            const double *a = l - j, *b = l + j;
            double kj = k.w[j];
            for (int x = 0; x < w; x++) o[x] += (a[x] + b[x]) * kj;
        }
    }
    mem_free(line);
}

/* The stack is filtered in strips of rows (each with the rows around it that the filter along y needs), one
   strip per task: every pixel gets exactly the sums of a filter of the whole stack, with little memory. */
enum { FILTER_PLAIN, FILTER_BACKGROUND, FILTER_LOG };
enum { STRIP_ROWS = 32 };
typedef struct {
    int kind, d, h, w;
    const double *in; double *out;            /* FILTER_PLAIN */
    const u16 *in16; u16 *out16;              /* FILTER_BACKGROUND, FILTER_LOG */
    Weights k[3][2];                          /* per axis: plain gaussian, second derivative */
    bool use[3];                              /* SciPy skips an axis with sigma 0 */
    int order[3];                             /* FILTER_PLAIN: 0 or 2 per axis */
    Edge edge;
} FilterJob;

typedef struct { const FilterJob *j; int y0, y1, lo, hi; } Strip;

/* Work memory of the strips is kept and handed from task to task: asking the system for fresh memory for every
   strip costs more than the filtering itself when many threads do it at once (most of all on Windows). */
enum { SCRATCH_SETS = 256, SCRATCH_BUFFERS = 5 };
typedef struct { double *p[SCRATCH_BUFFERS]; size_t n[SCRATCH_BUFFERS]; bool taken; } Scratch;
static Scratch scratch[SCRATCH_SETS];
static Mutex *scratch_lock;
static Scratch *scratch_take(void)
{
    Scratch *s = NULL;
    mutex_lock(scratch_lock);
    for (int i = 0; i < SCRATCH_SETS && !s; i++) if (!scratch[i].taken) { s = &scratch[i]; s->taken = true; }
    mutex_unlock(scratch_lock);
    if (!s) fail("too many threads filter at once");
    return s;
}
static double *scratch_buffer(Scratch *s, int i, size_t n)
{
    if (s->n[i] < n) { mem_free(s->p[i]); s->p[i] = NULL; s->n[i] = 0; s->p[i] = NEW_RAW(double, n); s->n[i] = n; }
    return s->p[i];
}
static void scratch_give(Scratch *s)
{
    mutex_lock(scratch_lock);
    s->taken = false;
    mutex_unlock(scratch_lock);
}
static void scratch_free(bool release)       /* release = false after a failure: the guard has freed the memory already */
{
    for (int i = 0; i < SCRATCH_SETS; i++) {
        for (int b = 0; b < SCRATCH_BUFFERS; b++) { if (release) mem_free(scratch[i].p[b]); scratch[i].p[b] = NULL; scratch[i].n[b] = 0; }
        scratch[i].taken = false;
    }
}

/* in: rows lo..hi after the z pass; out: rows y0..y1 filtered along y and x (tmp: rows y0..y1) */
static void strip_yx(const Strip *s, const double *in, double *tmp, double *out, int order_y, int order_x)
{
    const FilterJob *j = s->j;
    int rows = s->y1 - s->y0, in_rows = s->hi - s->lo;
    size_t n = (size_t)j->d * (size_t)rows * (size_t)j->w;
    if (j->use[1]) pass_y(in, s->lo, in_rows, tmp, s->y0, s->y1, j->d, j->h, j->w, j->k[1][order_y == 2], j->edge);
    else memcpy(tmp, in, sizeof(double) * n);                 /* lo = y0 and hi = y1 then */
    if (j->use[2]) pass_x(tmp, out, (size_t)j->d * (size_t)rows, j->w, j->k[2][order_x == 2], j->edge);
    else memcpy(out, tmp, sizeof(double) * n);
}

static void filter_strip(void *ctx, int index)
{
    const FilterJob *j = ctx;
    check_cancel();
    Strip s = { j, index * STRIP_ROWS, MIN(j->h, (index + 1) * STRIP_ROWS), 0, 0 };
    int reach = j->use[1] ? MAX(j->k[1][0].r, j->k[1][1].r) : 0, d = j->d, w = j->w;
    s.lo = MAX(0, s.y0 - reach);
    s.hi = MIN(j->h, s.y1 + reach);
    int in_rows = s.hi - s.lo, rows = s.y1 - s.y0;
    size_t in_plane = (size_t)in_rows * (size_t)w, in_n = (size_t)d * in_plane, n = (size_t)d * (size_t)rows * (size_t)w;
    Scratch *sc = scratch_take();
    double *a = scratch_buffer(sc, 0, in_n), *zf = scratch_buffer(sc, 1, in_n), *tmp = scratch_buffer(sc, 2, n), *sum = scratch_buffer(sc, 3, n), *v = NULL;

    /* the pixels of the strip as doubles; 16-bit pixels as skimage.img_as_float64 scales them */
    for (int z = 0; z < d; z++) {
        double *o = a + (size_t)z * in_plane;
        size_t from = ((size_t)z * (size_t)j->h + (size_t)s.lo) * (size_t)w;
        if (j->kind == FILTER_PLAIN) memcpy(o, j->in + from, sizeof(double) * in_plane);
        else { const u16 *p = j->in16 + from; for (size_t i = 0; i < in_plane; i++) o[i] = p[i] * (1.0 / 65535); }
    }

    if (j->kind == FILTER_LOG) {
        /* scipy.ndimage.gaussian_laplace: the sum over the axes of (second derivative along it, gaussian along the others) */
        v = scratch_buffer(sc, 4, n);
        const double *z2 = a, *z0 = a;
        if (j->use[0]) { pass_z(a, zf, d, in_plane, j->k[0][1], j->edge); z2 = zf; }
        strip_yx(&s, z2, tmp, sum, 0, 0);
        if (j->use[0]) { pass_z(a, zf, d, in_plane, j->k[0][0], j->edge); z0 = zf; }
        strip_yx(&s, z0, tmp, v, 2, 0);
        for (size_t i = 0; i < n; i++) sum[i] += v[i];
        strip_yx(&s, z0, tmp, v, 0, 2);
        for (size_t i = 0; i < n; i++) sum[i] += v[i];
    } else {
        const double *z0 = a;
        int oz = j->kind == FILTER_PLAIN ? j->order[0] : 0, oy = j->kind == FILTER_PLAIN ? j->order[1] : 0, ox = j->kind == FILTER_PLAIN ? j->order[2] : 0;
        if (j->use[0]) { pass_z(a, zf, d, in_plane, j->k[0][oz == 2], j->edge); z0 = zf; }
        strip_yx(&s, z0, tmp, sum, oy, ox);
    }

    size_t plane = (size_t)rows * (size_t)w;
    for (int z = 0; z < d; z++) {
        const double *r = sum + (size_t)z * plane;
        size_t to = ((size_t)z * (size_t)j->h + (size_t)s.y0) * (size_t)w;
        if (j->kind == FILTER_PLAIN) memcpy(j->out + to, r, sizeof(double) * plane);
        else if (j->kind == FILTER_BACKGROUND) {
            /* clipped to 0..1, back to 16 bits (skimage.img_as_uint), then subtracted where the pixel is brighter */
            const u16 *p = j->in16 + to;
            u16 *o = j->out16 + to;
            for (size_t i = 0; i < plane; i++) {
                double f = r[i] < 0 ? 0 : r[i] > 1 ? 1 : r[i];
                u16 g = (u16)rint(f * 65535.0);
                o[i] = p[i] > g ? (u16)(p[i] - g) : 0;
            }
        } else {
            /* sign turned, negative values 0, back to 16 bits */
            u16 *o = j->out16 + to;
            for (size_t i = 0; i < plane; i++) {
                double f = -r[i];
                if (!(f > 0)) f = 0;
                f = rint(f * 65535.0);
                o[i] = (u16)(f > 65535 ? 65535 : f);
            }
        }
    }
    scratch_give(sc);
}

/* ---- the filters on the graphics card ---- */
static bool card_wanted;                      /* "gpu_spot_detection" */
static int card_state;                        /* 0 not tried, 1 gives the numbers of the processor, -1 not used */
static bool card_used;
void spots_use_card(bool on) { card_wanted = on; }
bool spots_on_card(void) { return card_used; }
static bool filter_on_card(const FilterJob *j, int rows_most)
{
    CudaFilter f = { .kind = j->kind == FILTER_BACKGROUND ? 1 : 2, .d = j->d, .h = j->h, .w = j->w, .in = j->in16, .out = j->out16, .nearest = j->edge == EDGE_NEAREST };
    for (int a = 0; a < 3; a++) {
        f.use[a] = j->use[a];
        for (int o = 0; o < 2; o++) { f.k[a][o] = j->k[a][o].w; f.r[a][o] = j->k[a][o].r; }
    }
    return cuda_filter(&f, rows_most);
}
static void filter_on_processor(FilterJob *j)
{
    static Mutex *one;                        /* one filter at a time: the work memory is shared */
    if (!one) { one = mutex_new(); scratch_lock = mutex_new(); }
    mutex_lock(one);
    Guard g;
    bool ok = TRY(&g);
    if (ok) { parallel_for((j->h + STRIP_ROWS - 1) / STRIP_ROWS, filter_strip, j); guard_ok(&g); }
    scratch_free(ok);
    mutex_unlock(one);
    if (!ok) fail("%s", g.message);
}
/* Before the card is trusted: a small stack with awkward sizes through this filter on the card (in strips of 16 rows)
   and on the processor. The sums must be the same doubles, bit for bit, and the pixels made of them the same. Once
   per kind of filter is enough: the code on the card is the same for every stack. */
static bool card_agrees(const FilterJob *real)
{
    enum { D = 7, H = 45, W = 53 };
    size_t n = (size_t)D * H * W;
    u16 *in = NEW_RAW(u16, n), *a = NEW_RAW(u16, n), *b = NEW_RAW(u16, n);
    double *x = NEW_RAW(double, n), *sum = NEW_RAW(double, n), *part = NEW_RAW(double, n), *card = NEW_RAW(double, n);
    u32 seed = 2024;
    for (size_t i = 0; i < n; i++) {                           /* noise, with a few very bright and very dark pixels */
        seed = seed * 1664525u + 1013904223u;
        u32 v = seed >> 16;
        in[i] = (u16)(v % 97 == 0 ? 65535 : v % 89 == 0 ? 0 : v % 6000);
        x[i] = in[i] * (1.0 / 65535);
    }
    /* the sums on the processor: the plain filter makes them with the same passes */
    FilterJob p = *real;
    p.kind = FILTER_PLAIN; p.d = D; p.h = H; p.w = W; p.in = x; p.in16 = NULL; p.out16 = NULL;
    for (int turn = 0; turn < (real->kind == FILTER_LOG ? 3 : 1); turn++) {
        for (int q = 0; q < 3; q++) p.order[q] = real->kind == FILTER_LOG && q == turn ? 2 : 0;
        p.out = turn ? part : sum;
        filter_on_processor(&p);
        if (turn) for (size_t i = 0; i < n; i++) sum[i] += part[i];
    }
    FilterJob j = *real;
    j.d = D; j.h = H; j.w = W; j.in16 = in;
    j.out16 = a;
    filter_on_processor(&j);
    j.out16 = b;
    CudaFilter f = { .kind = j.kind == FILTER_BACKGROUND ? 1 : 2, .d = D, .h = H, .w = W, .in = in, .out = b, .nearest = j.edge == EDGE_NEAREST, .raw = card };
    for (int q = 0; q < 3; q++) { f.use[q] = j.use[q]; for (int o = 0; o < 2; o++) { f.k[q][o] = j.k[q][o].w; f.r[q][o] = j.k[q][o].r; } }
    bool same = cuda_filter(&f, 16) && !memcmp(sum, card, n * sizeof(double));
    f.raw = NULL;
    same = same && cuda_filter(&f, 16) && !memcmp(a, b, n * sizeof(u16));
    mem_free(in); mem_free(a); mem_free(b); mem_free(x); mem_free(sum); mem_free(part); mem_free(card);
    return same;
}

static void filter_run(FilterJob *j, const double sigma[3], bool derivative)
{
    for (int a = 0; a < 3; a++) {
        if (!(sigma[a] >= 0)) fail("gaussian filter: sigma must not be negative");
        j->use[a] = sigma[a] > 1e-15;
        j->k[a][0] = j->k[a][1] = (Weights){ NULL, 0 };
        if (!j->use[a]) continue;
        j->k[a][0] = gauss_weights(sigma[a], 0);
        if (derivative) j->k[a][1] = gauss_weights(sigma[a], 2);
    }
    bool done = false;
    card_used = false;
    if (j->kind != FILTER_PLAIN && card_wanted && card_state >= 0 && cuda_ready()) {
        static bool checked[3];
        if (!checked[j->kind]) {
            checked[j->kind] = true;
            if (card_agrees(j)) card_state = 1;
            else {
                card_state = -1;
                log_line("the spot filters on the graphics card do not give exactly the numbers of the processor (or the card cannot run them): the processor does them");
            }
        }
        if (card_state > 0) done = card_used = filter_on_card(j, 0);
    }
    if (!done) filter_on_processor(j);
    for (int a = 0; a < 3; a++) { weights_free(j->k[a][0]); weights_free(j->k[a][1]); }
}

void gauss_filter3(const double *in, double *out, int d, int h, int w, const double sigma[3], const int order[3], Edge e)
{
    FilterJob j = { .kind = FILTER_PLAIN, .d = d, .h = h, .w = w, .in = in, .out = out, .edge = e };
    bool derivative = false;
    for (int a = 0; a < 3; a++) {
        if (order[a] != 0 && order[a] != 2) fail("gaussian filter: order %d is not supported", order[a]);
        j.order[a] = order[a];
        if (order[a] == 2) derivative = true;
    }
    filter_run(&j, sigma, derivative);
}

/* bigfish.stack.remove_background_gaussian: skimage.filters.gaussian (edge pixels repeated), subtracted */
Arr remove_background(Arr stack, const double sigma[3])
{
    need_u16(stack, "background filter");
    Arr out = arr_new(U16, stack.d, stack.h, stack.w);
    FilterJob j = { .kind = FILTER_BACKGROUND, .d = stack.d, .h = stack.h, .w = stack.w, .in16 = stack.p, .out16 = out.p, .edge = EDGE_NEAREST };
    filter_run(&j, sigma, false);
    return out;
}

/* bigfish.stack.log_filter: scipy.ndimage.gaussian_laplace (edges mirrored) */
Arr log_filter(Arr filtered, const double sigma[3])
{
    need_u16(filtered, "LoG filter");
    Arr out = arr_new(U16, filtered.d, filtered.h, filtered.w);
    FilterJob j = { .kind = FILTER_LOG, .d = filtered.d, .h = filtered.h, .w = filtered.w, .in16 = filtered.p, .out16 = out.p, .edge = EDGE_REFLECT };
    filter_run(&j, sigma, true);
    return out;
}

/* ---- local maxima ---------------------------------------------------------------------------------- */
typedef struct { const u16 *in; u16 *out; u8 *mask; const u16 *original; int d, h, w, reach; } MaxJob;

static void max_z_row(void *ctx, int y)
{
    MaxJob *j = ctx;
    size_t plane = (size_t)j->h * (size_t)j->w, row = (size_t)y * (size_t)j->w;
    for (int z = 0; z < j->d; z++) {
        u16 *o = j->out + (size_t)z * plane + row;
        memcpy(o, j->in + (size_t)z * plane + row, sizeof(u16) * (size_t)j->w);
        for (int k = -j->reach; k <= j->reach; k++) {
            if (!k) continue;
            const u16 *a = j->in + (size_t)edge_index(z + k, j->d, EDGE_REFLECT) * plane + row;
            for (int x = 0; x < j->w; x++) if (a[x] > o[x]) o[x] = a[x];
        }
    }
}

static void max_y_plane(void *ctx, int z)
{
    MaxJob *j = ctx;
    size_t plane = (size_t)j->h * (size_t)j->w;
    const u16 *in = j->in + (size_t)z * plane;
    for (int y = 0; y < j->h; y++) {
        u16 *o = j->out + (size_t)z * plane + (size_t)y * (size_t)j->w;
        memcpy(o, in + (size_t)y * (size_t)j->w, sizeof(u16) * (size_t)j->w);
        for (int k = -j->reach; k <= j->reach; k++) {
            if (!k) continue;
            const u16 *a = in + (size_t)edge_index(y + k, j->h, EDGE_REFLECT) * (size_t)j->w;
            for (int x = 0; x < j->w; x++) if (a[x] > o[x]) o[x] = a[x];
        }
    }
}

/* the maximum along x, compared with the unfiltered pixel */
static void max_x_plane(void *ctx, int z)
{
    MaxJob *j = ctx;
    check_cancel();
    size_t plane = (size_t)j->h * (size_t)j->w;
    int w = j->w, r = j->reach;
    u16 *line = NEW_RAW(u16, (size_t)w + 2 * (size_t)r + 1), *l = line + r;
    for (int y = 0; y < j->h; y++) {
        size_t at = (size_t)z * plane + (size_t)y * (size_t)w;
        const u16 *c = j->in + at, *orig = j->original + at;
        u8 *m = j->mask + at;
        memcpy(l, c, sizeof(u16) * (size_t)w);
        for (int k = 1; k <= r; k++) { l[-k] = c[edge_index(-k, w, EDGE_REFLECT)]; l[w - 1 + k] = c[edge_index(w - 1 + k, w, EDGE_REFLECT)]; }
        for (int x = 0; x < w; x++) {
            u16 best = l[x - r];
            for (int k = -r + 1; k <= r; k++) if (l[x + k] > best) best = l[x + k];
            m[x] = orig[x] == best;
        }
    }
    mem_free(line);
}

static void maxima_on_processor(Arr log, const int reach[3], Arr mask)
{
    size_t n = arr_count(log);
    u16 *a = NEW_RAW(u16, n), *b = NEW_RAW(u16, n);
    MaxJob j = { log.p, a, mask.p, log.p, log.d, log.h, log.w, reach[0] };
    parallel_for(log.h, max_z_row, &j);
    j.in = a; j.out = b; j.reach = reach[1];
    parallel_for(log.d, max_y_plane, &j);
    j.in = b; j.reach = reach[2];
    parallel_for(log.d, max_x_plane, &j);
    mem_free(a); mem_free(b);
}

/* bigfish local_maximum_detection: scipy.ndimage.maximum_filter of size 2 * ceil(distance) + 1 per axis, edges mirrored */
Arr local_maxima(Arr log, const double distance[3])
{
    need_u16(log, "local maxima");
    int reach[3];
    for (int a = 0; a < 3; a++) {
        double c = ceil(distance[a]);
        if (!(c >= 0) || c > 32767) fail("local maxima: the minimal distance must be between 0 and 32767 pixels");
        reach[a] = (int)c;
    }
    Arr mask = arr_new(U8, log.d, log.h, log.w);
    if (card_wanted && card_state >= 0 && cuda_ready()) {
        /* once: a small stack on the card (in strips of 16 rows) and on the processor must give the same */
        static int agrees;
        if (!agrees) {
            enum { D = 7, H = 45, W = 53 };
            Arr t = arr_new(U16, D, H, W), m1 = arr_new(U8, D, H, W), m2 = arr_new(U8, D, H, W);
            u32 seed = 77;
            for (size_t i = 0; i < arr_count(t); i++) { seed = seed * 1664525u + 1013904223u; ((u16 *)t.p)[i] = (u16)((seed >> 16) % 40); }
            maxima_on_processor(t, reach, m1);
            agrees = cuda_maxima(t.p, m2.p, D, H, W, reach, 16) && !memcmp(m1.p, m2.p, arr_count(t)) ? 1 : -1;
            if (agrees < 0) log_line("the local maxima on the graphics card differ from the processor (or the card cannot run them): the processor does them");
            arr_free(&t); arr_free(&m1); arr_free(&m2);
        }
        if (agrees > 0 && cuda_maxima(log.p, mask.p, log.d, log.h, log.w, reach, 0)) return mask;
    }
    maxima_on_processor(log, reach, mask);
    return mask;
}

/* ---- spots above a threshold ------------------------------------------------------------------------ */
static void same_size(Arr a, Arr b, const char *what)
{
    if (a.d != b.d || a.h != b.h || a.w != b.w) fail("%s: the images differ in size", what);
}

/* bigfish spots_thresholding: maxima brighter than the threshold; touching ones (corners count) become one spot
   at their mean position, cut to whole numbers. In the order of skimage.measure.label. */
/* Groups of neighbouring pixels (26-connected) among a list of pixel positions in increasing order; number[k] is the
   group of pixel k, 1.. in reading order of each group's first pixel - what labelling the whole stack would give,
   without touching the whole stack. Returns the number of groups. */
static int root_of(int *up, int k) { while (up[k] != k) { up[k] = up[up[k]]; k = up[k]; } return k; }
static int sparse_groups(const size_t *at, int n, int h, int w, int *number)
{
    size_t plane = (size_t)h * (size_t)w;
    int *up = NEW_RAW(int, n + 1);
    for (int k = 0; k < n; k++) {
        up[k] = k;
        size_t i = at[k];
        int z = (int)(i / plane), y = (int)(i % plane / (size_t)w), x = (int)(i % (size_t)w);
        for (int dz = -1; dz <= 0; dz++) for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            if (dz * 9 + dy * 3 + dx >= 0) continue;
            int zz = z + dz, yy = y + dy, xx = x + dx;
            if (zz < 0 || yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
            size_t o = (size_t)zz * plane + (size_t)yy * (size_t)w + (size_t)xx;
            int lo = 0, hi = k - 1, found = -1;
            while (lo <= hi) { int mid = lo + (hi - lo) / 2; if (at[mid] == o) { found = mid; break; } if (at[mid] < o) lo = mid + 1; else hi = mid - 1; }
            if (found < 0) continue;
            int r = root_of(up, found), q = root_of(up, k);
            if (r < q) up[q] = r; else if (q < r) up[r] = q;
        }
    }
    int count = 0;
    for (int k = 0; k < n; k++) {
        int r = root_of(up, k);
        number[k] = r == k ? ++count : number[r];
    }
    mem_free(up);
    return count;
}

/* The positions of the pixels brighter than a threshold (and, with a mask, marked in it), in reading order. The
   planes are searched on all cores and their lists joined in the order of the planes. */
typedef struct { size_t *v; int n, cap; } Places;
typedef struct { const u16 *v; const u8 *m; size_t plane; double threshold; Places *found; } PlaceJob;
static void places_plane(void *ctx, int z)
{
    PlaceJob *j = ctx;
    Places list = {0};
    size_t from = (size_t)z * j->plane, to = from + j->plane;
    const u16 *v = j->v; const u8 *m = j->m; double threshold = j->threshold;
    if (m) { for (size_t i = from; i < to; i++) if (m[i] && v[i] > threshold) PUSH(list, i); }
    else for (size_t i = from; i < to; i++) if (v[i] > threshold) PUSH(list, i);
    j->found[z] = list;
}
static Places places_above(const u16 *v, const u8 *m, int planes, size_t plane, double threshold, const char *too_many)
{
    PlaceJob j = { v, m, plane, threshold, NEW(Places, (size_t)planes + 1) };
    parallel_for(planes, places_plane, &j);
    size_t total = 0;
    for (int z = 0; z < planes; z++) total += (size_t)j.found[z].n;
    if (total >= 0x7ffffff0) fail("%s", too_many);
    Places all = { NEW_RAW(size_t, total + 1), 0, (int)total + 1 };
    for (int z = 0; z < planes; z++) {
        if (j.found[z].n) memcpy(all.v + all.n, j.found[z].v, sizeof(size_t) * (size_t)j.found[z].n);
        all.n += j.found[z].n;
        mem_free(j.found[z].v);
    }
    mem_free(j.found);
    return all;
}

Table spots_above(Arr log, Arr maxima, double threshold)
{
    need_u16(log, "spots");
    same_size(log, maxima, "spots");
    if (maxima.type != U8) fail("spots: the mask of maxima must have 8-bit pixels");
    if (isnan(threshold)) return table_new(0, 3);
    size_t n = arr_count(log), plane = (size_t)log.h * (size_t)log.w, any = 0;
    const u16 *v = log.p;
    const u8 *m = maxima.p;
    /* the maxima above the threshold are few: they are listed and joined into groups of neighbours (26-connected),
       numbered in reading order like a label image would be */
    (void)n;
    Places at = places_above(v, m, log.d, plane, threshold, "spots: too many maxima above the threshold");
    any = (size_t)at.n;
    if (!any) { mem_free(at.v); return table_new(0, 3); }
    int *number = NEW_RAW(int, at.n);
    int count = sparse_groups(at.v, at.n, log.h, log.w, number);
    i64 *sum = NEW(i64, ((size_t)count + 1) * 4);
    for (int k = 0; k < at.n; k++) {
        size_t i = at.v[k];
        i64 *s = sum + (size_t)number[k] * 4;
        s[0] += (i64)(i / plane); s[1] += (i64)(i % plane / (size_t)log.w); s[2] += (i64)(i % (size_t)log.w); s[3]++;
    }
    mem_free(number); mem_free(at.v);
    Table t = table_new(count, 3);
    for (int k = 0; k < count; k++) for (int c = 0; c < 3; c++)
        t.v[(size_t)k * 3 + (size_t)c] = (i64)((double)sum[((size_t)k + 1) * 4 + (size_t)c] / (double)sum[((size_t)k + 1) * 4 + 3]);
    mem_free(sum);
    return t;
}

/* ---- automatic threshold ---------------------------------------------------------------------------- */
/* bigfish get_breaking_point: where the curve stops falling faster than its mean slope */
static double breaking_point(const double *x, const double *y, int n)
{
    if (n < 2) fail("automatic threshold: the curve of spot counts is too short (%d point)", n);
    double slope = (y[n - 1] - y[0]) / n;
    bool *faster = NEW(bool, n);                                 /* "gradient >= slope" */
    for (int i = 0; i < n; i++) {
        double g = i == 0 ? y[1] - y[0] : i == n - 1 ? y[n - 1] - y[n - 2] : (y[i + 1] - y[i - 1]) / 2.0;
        faster[i] = g >= slope;
    }
    int j = 0, i;
    while (j < n && faster[j]) j++;
    if (j == n) { mem_free(faster); fail("automatic threshold: the curve of spot counts has no bend"); }
    for (i = j; i < n && !faster[i]; i++) {}
    if (i == n) i = n - 1;
    mem_free(faster);
    return x[i];
}

/* bigfish _get_candidate_thresholds + _get_spot_counts + get_breaking_point (as in detect_spots with threshold None) */
ThresholdCurve threshold_curve(Arr log_image, Arr maxima)
{
    need_u16(log_image, "automatic threshold");
    same_size(log_image, maxima, "automatic threshold");
    if (maxima.type != U8) fail("automatic threshold: the mask of maxima must have 8-bit pixels");
    ThresholdCurve c;
    memset(&c, 0, sizeof c);
    c.chosen = NAN;
    size_t n = arr_count(log_image);
    const u16 *v = log_image.p;
    const u8 *m = maxima.p;

    /* candidates: 0 .. the 99.9999th percentile of all pixels, in steps of 1 (100 steps when it is below 100) */
    c.end_range = (int)quantile_u16(v, n, 99.9999 / 100.0);
    int count = c.end_range < 100 ? 100 : c.end_range + 1;
    double *t = NEW(double, count), step = (double)c.end_range / 99;
    for (int i = 0; i < count; i++) t[i] = c.end_range < 100 ? i * step : i;
    if (c.end_range < 100) t[99] = c.end_range;

    /* above[k]: maxima with a value >= k (only values above the first candidate, 0, count) */
    i64 *above = NEW(i64, 65538);
    for (size_t i = 0; i < n; i++) if (m[i] && v[i] > t[0]) above[v[i]]++;
    for (int k = 65535; k >= 0; k--) above[k] += above[k + 1];

    /* log of the counts, moving average over 5 (the ends mirrored, a running sum as in Big-FISH) */
    double *padded = NEW(double, (size_t)count + 4), *avg = NEW(double, count);
    for (int i = 0; i < count; i++) {
        double f = floor(t[i]);
        i64 k = f >= 65535 ? 0 : above[(int)f + 1];
        padded[i + 2] = log((double)k);                         /* log(0) = -inf, as in NumPy */
    }
    for (int i = 1; i <= 2; i++) { padded[2 - i] = padded[2 + i]; padded[count + 1 + i] = padded[count + 1 - i]; }
    double *running = NEW(double, (size_t)count + 5);
    for (int i = 1; i <= count + 4; i++) {
        running[i] = running[i - 1] + padded[i - 1];
        if (i >= 5) avg[i - 5] = (running[i] - running[i - 5]) / 5;
    }

    /* only the part above 2: the tail of the curve would flatten the slope */
    c.threshold = t;
    c.count = NEW(double, count);
    for (int i = 0; i < count; i++) if (avg[i] > 2) c.count[c.n++] = avg[i];
    mem_free(above); mem_free(padded); mem_free(avg); mem_free(running);
    if (c.n > 0) c.chosen = breaking_point(c.threshold, c.count, c.n);
    return c;
}

double spot_seconds[3];
/* ---- detection (buddy.spots.detection.detect_spots) --------------------------------------------------- */
Detection detect_spots(Arr stack, Arr filtered, int ifx_1, int ifx_2, const SpotSettings *s, bool keep)
{
    need_u16(stack, "spot detection");
    need_u16(filtered, "spot detection");
    same_size(stack, filtered, "spot detection");
    Detection r;
    memset(&r, 0, sizeof r);
    double px[3];
    spot_radius_px(s, px);
    double tic = now();
    Arr log = log_filter(filtered, px);
    spot_seconds[0] = now() - tic; tic = now();
    Arr maxima = local_maxima(log, px);
    spot_seconds[1] = now() - tic; tic = now();
    r.threshold = s->threshold;
    if (isnan(r.threshold)) {
        r.curve = threshold_curve(log, maxima);
        r.threshold = r.curve.chosen;
    }
    Table all = spots_above(log, maxima, r.threshold);
    spot_seconds[2] = now() - tic;

    /* the spots of the in-focus planes, with the pixel under them in the stack and in the filtered stack */
    int n = 0;
    for (int i = 0; i < all.n; i++) n += all.v[(size_t)i * 3] >= ifx_1 && all.v[(size_t)i * 3] < ifx_2;
    r.spots = table_new(n, 5);
    const u16 *raw = stack.p, *f = filtered.p;
    i64 *o = r.spots.v;
    for (int i = 0; i < all.n; i++) {
        const i64 *p = all.v + (size_t)i * 3;
        if (p[0] < ifx_1 || p[0] >= ifx_2) continue;
        size_t at = ((size_t)p[0] * (size_t)stack.h + (size_t)p[1]) * (size_t)stack.w + (size_t)p[2];
        o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = raw[at]; o[4] = f[at];
        o += 5;
    }
    mem_free(all.v);
    if (keep) { r.log = log; r.maxima = maxima; }
    else { arr_free(&log); arr_free(&maxima); }
    return r;
}

/* ---- reference spot (bigfish.detection.utils.build_reference_spot) ----------------------------------- */
static int by_u16(const void *a, const void *b) { return (int)*(const u16 *)a - (int)*(const u16 *)b; }

/* The alpha percentile, pixel by pixel, of the boxes around up to 2000 randomly chosen spots (boxes that are cut
   by the border of the stack are left out). The choice follows np.random.shuffle. */
Arr reference_spot(Arr image, Table spots, const double scale[3], const double radius[3], double alpha, Mt *random)
{
    need_u16(image, "reference spot");
    if (spots.cols < 3) fail("reference spot: the spots need the columns z, y, x");
    if (alpha < 0 || alpha > 1) fail("reference spot: alpha must be between 0 and 1, not %g", alpha);
    int rz = (int)ceil(sqrt(3.0) * (radius[0] / scale[0])), ryx = (int)ceil(sqrt(3.0) * (radius[2] / scale[2]));
    int sz = 2 * rz + 1, syx = 2 * ryx + 1;
    Arr ref = arr_new(U16, sz, syx, syx);

    int *order = NEW(int, MAX(spots.n, 1));
    for (int i = 0; i < spots.n; i++) order[i] = i;
    mt_shuffle(random, order, spots.n);
    int take = MIN(2000, spots.n), kept = 0;
    size_t box = arr_count(ref);
    const i64 **whole = NEW(const i64 *, MAX(take, 1));
    for (int i = 0; i < take; i++) {
        const i64 *p = spots.v + (size_t)order[i] * (size_t)spots.cols;
        if (p[0] - rz < 0 || p[0] + rz > image.d - 1 || p[1] - ryx < 0 || p[1] + ryx > image.h - 1 || p[2] - ryx < 0 || p[2] + ryx > image.w - 1) continue;
        whole[kept++] = p;
    }
    if (kept <= 30) log_line("reference spot: only %d spots away from the border of the stack", kept);
    if (kept > 0) {
        const u16 *v = image.p;
        u16 *out = ref.p, *values = NEW_RAW(u16, kept);
        /* np.percentile(.., alpha * 100): linear interpolation between the two nearest of the sorted values */
        double at = (double)(kept - 1) * (alpha * 100 / 100);
        int below = (int)floor(at);
        double t = at - below;
        int next = MIN(below + 1, kept - 1);
        for (size_t i = 0; i < box; i++) {
            int z = (int)(i / ((size_t)syx * (size_t)syx)), y = (int)(i / (size_t)syx % (size_t)syx), x = (int)(i % (size_t)syx);
            for (int k = 0; k < kept; k++) {
                const i64 *p = whole[k];
                values[k] = v[((size_t)(p[0] - rz + z) * (size_t)image.h + (size_t)(p[1] - ryx + y)) * (size_t)image.w + (size_t)(p[2] - ryx + x)];
            }
            qsort(values, (size_t)kept, sizeof(u16), by_u16);
            out[i] = (u16)lerp_np(values[below], values[next], t);
        }
        mem_free(values);
    }
    mem_free(order); mem_free(whole);
    return ref;
}

/* ---- gaussian fit of the reference spot (bigfish modelize_spot = scipy.optimize.curve_fit with bounds) ---- */
enum { FIT_N = 7 };                                               /* mu z, y, x; sigma z, yx; amplitude; background */
typedef struct {
    int nz, ny, nx, m;
    double vz, vyx;
    const double *y;                                              /* the reference spot */
    double *iz, *iy, *ix;                                         /* scratch: the integral of the gaussian per pixel along each axis */
} FitModel;

/* bigfish _rescaled_erf for the pixels k = 0..n-1 of one axis (their positions are 32-bit floats in Big-FISH) */
static void axis_integral(double *out, int n, double voxel, double mu, double sigma)
{
    for (int k = 0; k < n; k++) {
        double g = (double)((float)k * (float)voxel);
        double low = g - voxel / 2, high = g + voxel / 2;
        double low_ = (low - mu) / (sqrt(2.0) * sigma), high_ = (high - mu) / (sqrt(2.0) * sigma);
        out[k] = sigma * sqrt(M_PI / 2) * (erf(high_) - erf(low_));
    }
}

/* model - data (bigfish gaussian_3d) */
static void fit_residuals(const FitModel *M, const double *p, double *f)
{
    axis_integral(M->iz, M->nz, M->vz, p[0], p[3]);
    axis_integral(M->iy, M->ny, M->vyx, p[1], p[4]);
    axis_integral(M->ix, M->nx, M->vyx, p[2], p[4]);
    double factor = p[5] / (M->vyx * M->vyx * M->vz);
    int i = 0;
    for (int z = 0; z < M->nz; z++) for (int y = 0; y < M->ny; y++) for (int x = 0; x < M->nx; x++, i++)
        f[i] = (p[6] + factor * (M->iz[z] * M->iy[y] * M->ix[x])) - M->y[i];
}

static bool all_finite(const double *v, int n)
{
    for (int i = 0; i < n; i++) if (!isfinite(v[i])) return false;
    return true;
}

static double dot(const double *a, const double *b, int n)
{
    double s = 0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

static double norm2(const double *a, int n) { return sqrt(dot(a, a, n)); }

/* scipy.optimize._numdiff.approx_derivative, '2-point' with bounds; J[i * n + k] = d f[i] / d x[k] */
static void fit_jacobian(const FitModel *M, const double *x0, const double *f0, const double *lb, const double *ub, double *J, double *f1)
{
    int n = FIT_N, m = M->m;
    double x1[FIT_N];
    memcpy(x1, x0, sizeof x1);
    for (int k = 0; k < n; k++) {
        double h = 1.4901161193847656e-08 * (x0[k] >= 0 ? 1.0 : -1.0) * fmax(1.0, fabs(x0[k]));
        double lower = x0[k] - lb[k], upper = ub[k] - x0[k], x = x0[k] + h;
        bool violated = x < lb[k] || x > ub[k], fitting = fabs(h) <= fmax(lower, upper);
        if (violated && fitting) h = -h;
        if (!fitting) h = upper >= lower ? upper : -lower;
        x1[k] += h;
        double dx = x1[k] - x0[k];
        fit_residuals(M, x1, f1);
        for (int i = 0; i < m; i++) J[(size_t)i * (size_t)n + (size_t)k] = (f1[i] - f0[i]) / dx;
        x1[k] = x0[k];
    }
}

/* Singular values of the rows x FIT_N matrix a (columns one after the other; destroyed), largest first, with V and
   U' f. One-sided Jacobi rotations: slower than LAPACK, but short and accurate for 7 columns. */
static void small_svd(double *a, int rows, const double *f, double *s, double *V, double *uf)
{
    int n = FIT_N;
    double v[FIT_N][FIT_N];
    for (int i = 0; i < n; i++) for (int k = 0; k < n; k++) v[i][k] = i == k;
    for (int sweep = 0; sweep < 100; sweep++) {
        bool turned = false;
        for (int p = 0; p < n - 1; p++) for (int q = p + 1; q < n; q++) {
            double *ap = a + (size_t)p * (size_t)rows, *aq = a + (size_t)q * (size_t)rows;
            double alpha = dot(ap, ap, rows), beta = dot(aq, aq, rows), gamma = dot(ap, aq, rows);
            if (gamma == 0 || fabs(gamma) <= 1e-15 * sqrt(alpha * beta)) continue;
            double zeta = (beta - alpha) / (2 * gamma);
            double t = (zeta >= 0 ? 1.0 : -1.0) / (fabs(zeta) + sqrt(1 + zeta * zeta));
            double c = 1 / sqrt(1 + t * t), sn = c * t;
            for (int i = 0; i < rows; i++) { double x = ap[i], y = aq[i]; ap[i] = c * x - sn * y; aq[i] = sn * x + c * y; }
            for (int i = 0; i < n; i++) { double x = v[i][p], y = v[i][q]; v[i][p] = c * x - sn * y; v[i][q] = sn * x + c * y; }
            turned = true;
        }
        if (!turned) break;
    }
    double len[FIT_N];
    int order[FIT_N];
    for (int k = 0; k < n; k++) { len[k] = norm2(a + (size_t)k * (size_t)rows, rows); order[k] = k; }
    for (int i = 1; i < n; i++) for (int k = i; k > 0 && len[order[k]] > len[order[k - 1]]; k--) { int t = order[k]; order[k] = order[k - 1]; order[k - 1] = t; }
    for (int k = 0; k < n; k++) {
        int c = order[k];
        s[k] = len[c];
        uf[k] = len[c] > 0 ? dot(a + (size_t)c * (size_t)rows, f, rows) / len[c] : 0;
        for (int i = 0; i < n; i++) V[i * n + k] = v[i][c];
    }
}

/* ---- scipy.optimize._lsq.common ---- */
static void cl_scaling(const double *x, const double *g, const double *lb, const double *ub, double *v, double *dv)
{
    for (int i = 0; i < FIT_N; i++) {
        v[i] = 1; dv[i] = 0;
        if (g[i] < 0 && isfinite(ub[i])) { v[i] = ub[i] - x[i]; dv[i] = -1; }
        if (g[i] > 0 && isfinite(lb[i])) { v[i] = x[i] - lb[i]; dv[i] = 1; }
    }
}

static void strictly_feasible(double *x, const double *lb, const double *ub, double rstep)
{
    for (int i = 0; i < FIT_N; i++) {
        int active = 0;
        if (rstep == 0) {
            if (x[i] <= lb[i]) active = -1;
            if (x[i] >= ub[i]) active = 1;
        } else {
            double lower = x[i] - lb[i], upper = ub[i] - x[i];
            if (isfinite(lb[i]) && lower <= fmin(upper, rstep * fmax(1, fabs(lb[i])))) active = -1;
            if (isfinite(ub[i]) && upper <= fmin(lower, rstep * fmax(1, fabs(ub[i])))) active = 1;
        }
        if (rstep == 0) {
            if (active < 0) x[i] = nextafter(lb[i], ub[i]);
            if (active > 0) x[i] = nextafter(ub[i], lb[i]);
        } else {
            if (active < 0) x[i] = lb[i] + rstep * fmax(1, fabs(lb[i]));
            if (active > 0) x[i] = ub[i] - rstep * fmax(1, fabs(ub[i]));
        }
        if (x[i] < lb[i] || x[i] > ub[i]) x[i] = 0.5 * (lb[i] + ub[i]);
    }
}

/* the largest step along s that stays inside the bounds; hits: which bound is reached (sign of s there) */
static double step_to_bound(const double *x, const double *s, const double *lb, const double *ub, int *hits)
{
    double steps[FIT_N], least = INFINITY;
    for (int i = 0; i < FIT_N; i++) {
        steps[i] = s[i] != 0 ? fmax((lb[i] - x[i]) / s[i], (ub[i] - x[i]) / s[i]) : INFINITY;
        if (steps[i] < least) least = steps[i];
    }
    if (hits) for (int i = 0; i < FIT_N; i++) hits[i] = steps[i] == least ? (s[i] > 0) - (s[i] < 0) : 0;
    return least;
}

/* J s for the scaled Jacobian Jh (m x n, row after row) */
static void times(const double *Jh, int m, const double *s, double *out)
{
    for (int i = 0; i < m; i++) out[i] = dot(Jh + (size_t)i * FIT_N, s, FIT_N);
}

static double diag_dot(const double *a, const double *diag, const double *b)
{
    double s = 0;
    for (int i = 0; i < FIT_N; i++) s += a[i] * diag[i] * b[i];
    return s;
}

static double evaluate_quadratic(const double *Jh, int m, const double *g, const double *s, const double *diag, double *work)
{
    times(Jh, m, s, work);
    double q = dot(work, work, m) + diag_dot(s, diag, s);
    return 0.5 * q + dot(s, g, FIT_N);
}

/* the 1-D quadratic a t^2 + b t + c along s (from s0 when given); work: 2 m values */
static void quadratic_1d(const double *Jh, int m, const double *g, const double *s, const double *diag, const double *s0, double *work, double *a, double *b, double *c)
{
    double *v = work, *u = work + m;
    times(Jh, m, s, v);
    *a = 0.5 * (dot(v, v, m) + diag_dot(s, diag, s));
    *b = dot(g, s, FIT_N);
    *c = 0;
    if (s0) {
        times(Jh, m, s0, u);
        *b += dot(u, v, m);
        *c = 0.5 * dot(u, u, m) + dot(g, s0, FIT_N);
        *b += diag_dot(s0, diag, s);
        *c += 0.5 * diag_dot(s0, diag, s0);
    }
}

static double minimize_1d(double a, double b, double lo, double hi, double c, double *value)
{
    double t[3] = { lo, hi, 0 }, best_t = lo, best = 0;
    int count = 2;
    if (a != 0) {
        double extremum = -0.5 * b / a;
        if (lo < extremum && extremum < hi) t[count++] = extremum;
    }
    for (int i = 0; i < count; i++) {
        double y = t[i] * (a * t[i] + b) + c;
        if (i == 0 || y < best) { best = y; best_t = t[i]; }
    }
    *value = best;
    return best_t;
}

/* the Levenberg-Marquardt step inside a trust region of radius Delta (scipy solve_lsq_trust_region) */
static void trust_region_step(int m, const double *uf, const double *s, const double *V, double Delta, double *alpha_io, double *p)
{
    int n = FIT_N;
    double suf[FIT_N], q[FIT_N];
    for (int i = 0; i < n; i++) suf[i] = s[i] * uf[i];
    bool full_rank = m >= n && s[n - 1] > DBL_EPSILON * m * s[0];
    if (full_rank) {
        for (int i = 0; i < n; i++) q[i] = uf[i] / s[i];
        for (int i = 0; i < n; i++) p[i] = -dot(V + i * n, q, n);
        if (norm2(p, n) <= Delta) { *alpha_io = 0; return; }
    }
    double alpha_upper = norm2(suf, n) / Delta, alpha_lower = 0, alpha = *alpha_io, phi, phi_prime;
#define PHI(al) do { \
        double sum = 0; \
        for (int i = 0; i < n; i++) { double den = s[i] * s[i] + (al); q[i] = suf[i] / den; sum += suf[i] * suf[i] / (den * den * den); } \
        double p_norm = norm2(q, n); \
        phi = p_norm - Delta; phi_prime = -sum / p_norm; \
    } while (0)
    if (full_rank) { PHI(0.0); alpha_lower = -phi / phi_prime; }
    if (!full_rank && alpha == 0) alpha = fmax(0.001 * alpha_upper, sqrt(alpha_lower * alpha_upper));
    for (int it = 0; it < 10; it++) {
        if (alpha < alpha_lower || alpha > alpha_upper) alpha = fmax(0.001 * alpha_upper, sqrt(alpha_lower * alpha_upper));
        PHI(alpha);
        if (phi < 0) alpha_upper = alpha;
        double ratio = phi / phi_prime;
        alpha_lower = fmax(alpha_lower, alpha - ratio);
        alpha -= (phi + Delta) * ratio / Delta;
        if (fabs(phi) < 0.01 * Delta) break;
    }
#undef PHI
    for (int i = 0; i < n; i++) q[i] = suf[i] / (s[i] * s[i] + alpha);
    for (int i = 0; i < n; i++) p[i] = -dot(V + i * n, q, n);
    double scale = Delta / norm2(p, n);
    for (int i = 0; i < n; i++) p[i] *= scale;
    *alpha_io = alpha;
}

/* scipy.optimize._lsq.trf.select_step: the trust-region step, its reflection at the bound, or the gradient step */
static double select_step(const double *x, const double *Jh, int m, const double *diag_h, const double *g_h, double *p, double *p_h,
                          const double *d, double Delta, const double *lb, const double *ub, double theta, double *work, double *step, double *step_h)
{
    int n = FIT_N, hits[FIT_N];
    bool inside = true;
    for (int i = 0; i < n; i++) { double t = x[i] + p[i]; if (!(t >= lb[i] && t <= ub[i])) inside = false; }
    if (inside) {
        memcpy(step, p, sizeof(double) * FIT_N); memcpy(step_h, p_h, sizeof(double) * FIT_N);
        return -evaluate_quadratic(Jh, m, g_h, p_h, diag_h, work);
    }
    double p_stride = step_to_bound(x, p, lb, ub, hits);
    double r_h[FIT_N], r[FIT_N], x_on_bound[FIT_N];
    for (int i = 0; i < n; i++) { r_h[i] = hits[i] ? -p_h[i] : p_h[i]; r[i] = d[i] * r_h[i]; }
    for (int i = 0; i < n; i++) { p[i] *= p_stride; p_h[i] *= p_stride; x_on_bound[i] = x[i] + p[i]; }

    /* how far the reflected direction can go: to the trust region or to a bound */
    double a = dot(r_h, r_h, n), b = dot(p_h, r_h, n), c = dot(p_h, p_h, n) - Delta * Delta;
    if (a == 0) fail("gaussian fit of the reference spot: the step is zero");
    if (c > 0) fail("gaussian fit of the reference spot: the step left the trust region");
    double disc = sqrt(b * b - a * c), q = -(b + copysign(disc, b)), t1 = q / a, t2 = c / q;
    double to_tr = t1 < t2 ? t2 : t1;
    double to_bound = step_to_bound(x_on_bound, r, lb, ub, NULL);
    double r_stride = fmin(to_bound, to_tr), r_lo, r_hi, r_value = INFINITY;
    if (r_stride > 0) {
        r_lo = (1 - theta) * p_stride / r_stride;
        r_hi = r_stride == to_bound ? theta * to_bound : to_tr;
    } else { r_lo = 0; r_hi = -1; }
    if (r_lo <= r_hi) {
        quadratic_1d(Jh, m, g_h, r_h, diag_h, p_h, work, &a, &b, &c);
        r_stride = minimize_1d(a, b, r_lo, r_hi, c, &r_value);
        for (int i = 0; i < n; i++) { r_h[i] = r_h[i] * r_stride + p_h[i]; r[i] = r_h[i] * d[i]; }
    }

    /* the trust-region step, pulled back from the bound */
    for (int i = 0; i < n; i++) { p[i] *= theta; p_h[i] *= theta; }
    double p_value = evaluate_quadratic(Jh, m, g_h, p_h, diag_h, work);

    /* the step along the gradient */
    double ag_h[FIT_N], ag[FIT_N], ag_value;
    for (int i = 0; i < n; i++) { ag_h[i] = -g_h[i]; ag[i] = d[i] * ag_h[i]; }
    to_tr = Delta / norm2(ag_h, n);
    to_bound = step_to_bound(x, ag, lb, ub, NULL);
    double ag_stride = to_bound < to_tr ? theta * to_bound : to_tr;
    quadratic_1d(Jh, m, g_h, ag_h, diag_h, NULL, work, &a, &b, &c);
    ag_stride = minimize_1d(a, b, 0, ag_stride, 0, &ag_value);
    for (int i = 0; i < n; i++) { ag_h[i] *= ag_stride; ag[i] *= ag_stride; }

    const double *best = ag, *best_h = ag_h;
    double value = ag_value;
    if (p_value < r_value && p_value < ag_value) { best = p; best_h = p_h; value = p_value; }
    else if (r_value < p_value && r_value < ag_value) { best = r; best_h = r_h; value = r_value; }
    memcpy(step, best, sizeof(double) * FIT_N); memcpy(step_h, best_h, sizeof(double) * FIT_N);
    return -value;
}

/* scipy.optimize.least_squares(method='trf', bounds) with its defaults (tolerances 1e-8, Jacobian by differences,
   exact trust-region solver). x: start, then the solution. Returns the status of SciPy (0 = did not converge). */
static int fit_trf(FitModel *M, double *x, const double *lb, const double *ub, int *evaluations)
{
    int n = FIT_N, m = M->m, rows = m + n, status = -1, nfev = 1, max_nfev = 100 * n;
    const double ftol = 1e-8, xtol = 1e-8, gtol = 1e-8;
    double *f = NEW(double, m), *f_new = NEW(double, m), *J = NEW(double, (size_t)m * (size_t)n), *Jh = NEW(double, (size_t)m * (size_t)n);
    double *aug = NEW(double, (size_t)rows * (size_t)n), *f_aug = NEW(double, rows), *work = NEW(double, 2 * (size_t)m);
    double g[FIT_N], v[FIT_N], dv[FIT_N], d[FIT_N], diag_h[FIT_N], g_h[FIT_N], s[FIT_N], V[FIT_N * FIT_N], uf[FIT_N];
    double p[FIT_N], p_h[FIT_N], step[FIT_N], step_h[FIT_N], x_new[FIT_N], x0[FIT_N];

    for (int i = 0; i < n; i++) if (!(x[i] >= lb[i] && x[i] <= ub[i])) fail("gaussian fit of the reference spot: the first guess is outside the bounds");
    strictly_feasible(x, lb, ub, 1e-10);
    memcpy(x0, x, sizeof x0);
    fit_residuals(M, x, f);
    if (!all_finite(f, m)) fail("gaussian fit of the reference spot: the first guess gives no finite values");
    fit_jacobian(M, x, f, lb, ub, J, f_new);
    double cost = 0.5 * dot(f, f, m), alpha = 0, g_norm = 0;
#define GRADIENT() for (int k = 0; k < n; k++) { double sum = 0; for (int i = 0; i < m; i++) sum += J[(size_t)i * (size_t)n + (size_t)k] * f[i]; g[k] = sum; }
    GRADIENT();
    cl_scaling(x, g, lb, ub, v, dv);
    double Delta = 0;
    for (int i = 0; i < n; i++) { double t = x0[i] / sqrt(v[i]); Delta += t * t; }
    Delta = sqrt(Delta);
    if (Delta == 0) Delta = 1.0;

    for (;;) {
        cl_scaling(x, g, lb, ub, v, dv);
        g_norm = 0;
        for (int i = 0; i < n; i++) g_norm = fmax(g_norm, fabs(g[i] * v[i]));
        if (g_norm < gtol) status = 1;
        if (status != -1 || nfev == max_nfev) break;

        /* the problem in the scaled ("hat") variables of Coleman and Li, with the rows that keep it away from the bounds */
        for (int i = 0; i < n; i++) { d[i] = sqrt(v[i]); diag_h[i] = g[i] * dv[i]; g_h[i] = d[i] * g[i]; }
        for (int i = 0; i < m; i++) for (int k = 0; k < n; k++) {
            double t = J[(size_t)i * (size_t)n + (size_t)k] * d[k];
            Jh[(size_t)i * (size_t)n + (size_t)k] = t;
            aug[(size_t)k * (size_t)rows + (size_t)i] = t;
        }
        for (int i = 0; i < n; i++) for (int k = 0; k < n; k++) aug[(size_t)k * (size_t)rows + (size_t)(m + i)] = i == k ? sqrt(diag_h[i]) : 0;
        memcpy(f_aug, f, sizeof(double) * (size_t)m);
        for (int i = 0; i < n; i++) f_aug[m + i] = 0;
        small_svd(aug, rows, f_aug, s, V, uf);

        double theta = fmax(0.995, 1 - g_norm), actual = -1, cost_new = cost;
        while (actual <= 0 && nfev < max_nfev) {
            trust_region_step(m, uf, s, V, Delta, &alpha, p_h);
            for (int i = 0; i < n; i++) p[i] = d[i] * p_h[i];
            double predicted = select_step(x, Jh, m, diag_h, g_h, p, p_h, d, Delta, lb, ub, theta, work, step, step_h);
            for (int i = 0; i < n; i++) x_new[i] = x[i] + step[i];
            strictly_feasible(x_new, lb, ub, 0);
            fit_residuals(M, x_new, f_new);
            nfev++;
            double step_h_norm = norm2(step_h, n);
            if (!all_finite(f_new, m)) { Delta = 0.25 * step_h_norm; continue; }
            cost_new = 0.5 * dot(f_new, f_new, m);
            actual = cost - cost_new;

            /* new radius of the trust region */
            double ratio = predicted > 0 ? actual / predicted : (predicted == 0 && actual == 0) ? 1 : 0, Delta_new = Delta;
            if (ratio < 0.25) Delta_new = 0.25 * step_h_norm;
            else if (ratio > 0.75 && step_h_norm > 0.95 * Delta) Delta_new = Delta * 2.0;

            double step_norm = norm2(step, n), x_norm = norm2(x, n);
            bool f_ok = actual < ftol * cost && ratio > 0.25, x_ok = step_norm < xtol * (xtol + x_norm);
            if (f_ok && x_ok) status = 4; else if (f_ok) status = 2; else if (x_ok) status = 3;
            if (status != -1) break;
            alpha *= Delta / Delta_new;
            Delta = Delta_new;
        }
        if (actual > 0) {
            memcpy(x, x_new, sizeof x_new);
            memcpy(f, f_new, sizeof(double) * (size_t)m);
            cost = cost_new;
            fit_jacobian(M, x, f, lb, ub, J, f_new);
            GRADIENT();
        }
    }
#undef GRADIENT
    if (status == -1) status = 0;
    *evaluations = nfev;
    mem_free(f); mem_free(f_new); mem_free(J); mem_free(Jh); mem_free(aug); mem_free(f_aug); mem_free(work);
    return status;
}

SpotFit fit_spot(Arr reference, const double scale[3], const double radius[3])
{
    need_u16(reference, "gaussian fit of the reference spot");
    FitModel M = { reference.d, reference.h, reference.w, (int)arr_count(reference), scale[0], scale[2], NULL, NULL, NULL, NULL };
    const u16 *v = reference.p;
    double *y = NEW(double, M.m);
    float *weighted = NEW(float, M.m);
    M.y = y;
    M.iz = NEW(double, M.nz); M.iy = NEW(double, M.ny); M.ix = NEW(double, M.nx);

    /* first guess: the centre of mass (32-bit sums as in Big-FISH), the expected radius, max - min and min */
    u64 area = 0;
    u16 lowest = v[0], highest = v[0];
    for (int i = 0; i < M.m; i++) { y[i] = v[i]; area += v[i]; lowest = MIN(lowest, v[i]); highest = MAX(highest, v[i]); }
    double p[FIT_N], lb[FIT_N], ub[FIT_N];
    for (int axis = 0; axis < 3; axis++) {
        int i = 0;
        float voxel = (float)(axis == 0 ? M.vz : M.vyx);
        for (int z = 0; z < M.nz; z++) for (int yy = 0; yy < M.ny; yy++) for (int x = 0; x < M.nx; x++, i++)
            weighted[i] = (float)v[i] * ((float)(axis == 0 ? z : axis == 1 ? yy : x) * voxel);
        p[axis] = (double)numpy_sum_f32(weighted, (size_t)M.m) / (double)area;
    }
    p[3] = radius[0]; p[4] = radius[2]; p[5] = highest - lowest; p[6] = lowest;
    for (int i = 0; i < FIT_N; i++) { lb[i] = -INFINITY; ub[i] = INFINITY; }
    lb[6] = 0;                                                    /* the background is not negative */

    SpotFit r;
    memset(&r, 0, sizeof r);
    if (!all_finite(p, FIT_N)) fail("gaussian fit of the reference spot: the reference spot is empty");
    r.status = fit_trf(&M, p, lb, ub, &r.evaluations);
    r.mu[0] = p[0]; r.mu[1] = p[1]; r.mu[2] = p[2];
    r.sigma_z = p[3]; r.sigma_yx = p[4]; r.amplitude = p[5]; r.background = p[6];
    mem_free(y); mem_free(weighted); mem_free(M.iz); mem_free(M.iy); mem_free(M.ix);
    return r;
}

/* ---- dense regions (bigfish.detection.decompose_dense) ------------------------------------------------ */
typedef struct { int box[6]; i64 area; double mean; } DenseRegion;      /* box: first z, y, x and one past the last */
typedef struct { float *v; int n, cap; } Floats;
typedef struct {
    Arr image;
    const DenseRegion *regions;
    double vz, vyx, factor, background;
    const double *table_z, *table_yx;                             /* integral of the gaussian per nm of distance */
    i64 size_z, size_yx;
    Floats *found;                                                /* per region: the centres of its gaussians (z, y, x in nm) */
} MixJob;

/* bigfish precompute_erf: the integral over one pixel at a distance of 0, 1, 2, .. nm from the centre */
static double *erf_table(i64 size, double voxel, double sigma)
{
    double *t = NEW(double, size);
    for (i64 i = 0; i < size; i++) {
        double low = (double)i - voxel / 2, high = (double)i + voxel / 2;
        double low_ = low / (sqrt(2.0) * sigma), high_ = high / (sqrt(2.0) * sigma);
        t[i] = sigma * sqrt(M_PI / 2) * (erf(high_) - erf(low_));
    }
    return t;
}

static void mix_axis(double *out, const float *grid, int n, float mu, const double *table, i64 size)
{
    for (int k = 0; k < n; k++) {
        i64 at = (i64)fabsf(grid[k] - mu);
        if (at >= size) fail("dense regions: a pixel is outside the table of the gaussian");
        out[k] = table[at];
    }
}

/* bigfish _gaussian_mixture_3d: gaussians are put on the brightest pixel of what is left of the region, as long
   as that makes the squared difference smaller (the last one, which did not, is dropped) */
static void mix_region(void *ctx, int index)
{
    MixJob *j = ctx;
    check_cancel();
    const int *box = j->regions[index].box;
    int nz = box[3] - box[0], ny = box[4] - box[1], nx = box[5] - box[2], n = nz * ny * nx;
    const u16 *v = j->image.p;
    double *raw = NEW_RAW(double, n), *sim = NEW(double, n), *res = NEW_RAW(double, n), *sq = NEW_RAW(double, n);
    double *az = NEW(double, nz), *ay = NEW(double, ny), *ax = NEW(double, nx);
    float *gz = NEW(float, nz), *gy = NEW(float, ny), *gx = NEW(float, nx);
    for (int k = 0; k < nz; k++) gz[k] = (float)k * (float)j->vz;
    for (int k = 0; k < ny; k++) gy[k] = (float)k * (float)j->vyx;
    for (int k = 0; k < nx; k++) gx[k] = (float)k * (float)j->vyx;
    int i = 0;
    for (int z = 0; z < nz; z++) for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++, i++) {
        raw[i] = v[((size_t)(box[0] + z) * (size_t)j->image.h + (size_t)(box[1] + y)) * (size_t)j->image.w + (size_t)(box[2] + x)];
        res[i] = raw[i];
        sq[i] = res[i] * res[i];
    }
    double ssr = numpy_sum(sq, (size_t)n), diff = -1, background = j->background;
    int count = 0;
    Floats *found = &j->found[index];
    while (diff < 0 || count == 1000) {
        int at = 0;
        for (i = 1; i < n; i++) if (res[i] > res[at]) at = i;
        float mu[3] = { gz[at / (ny * nx)], gy[at / nx % ny], gx[at % nx] };
        for (int c = 0; c < 3; c++) PUSH(*found, mu[c]);
        mix_axis(az, gz, nz, mu[0], j->table_z, j->size_z);
        mix_axis(ay, gy, ny, mu[1], j->table_yx, j->size_yx);
        mix_axis(ax, gx, nx, mu[2], j->table_yx, j->size_yx);
        i = 0;
        for (int z = 0; z < nz; z++) for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++, i++) {
            sim[i] += background + j->factor * (az[z] * ay[y] * ax[x]);
            res[i] = raw[i] - sim[i];
            sq[i] = res[i] * res[i];
        }
        double now_ssr = numpy_sum(sq, (size_t)n);
        diff = now_ssr - ssr;
        ssr = now_ssr;
        count++;
        background = 0;
    }
    if (count > 1 && count < 1000) found->n -= 3;
    mem_free(raw); mem_free(sim); mem_free(res); mem_free(sq); mem_free(az); mem_free(ay); mem_free(ax); mem_free(gz); mem_free(gy); mem_free(gx);
}

Decomposition decompose_spots(Arr stack, Table spots, const SpotSettings *s, bool keep)
{
    need_u16(stack, "dense regions");
    if (spots.n > 0 && spots.cols < 3) fail("dense regions: the spots need the columns z, y, x");
    if (s->alpha < 0 || s->alpha > 1) fail("dense regions: alpha must be between 0 and 1, not %g", s->alpha);
    if (!(s->beta >= 0)) fail("dense regions: beta must not be negative");
    if (!(s->gamma >= 0)) fail("dense regions: gamma must not be negative");
    Decomposition r;
    memset(&r, 0, sizeof r);
    r.region_threshold = -1;
    r.spots = table_new(spots.n, 3);
    for (int i = 0; i < spots.n; i++) memcpy(r.spots.v + (size_t)i * 3, spots.v + (size_t)i * (size_t)spots.cols, sizeof(i64) * 3);
    r.regions = table_new(0, 7);
    if (spots.n == 0) { r.reference = arr_new(U16, 5, 5, 5); return r; }

    /* the stack without its background (filter of gamma x the spot radius) */
    double px[3], wide[3];
    spot_radius_px(s, px);
    for (int a = 0; a < 3; a++) wide[a] = px[a] * s->gamma;
    Arr image = s->gamma > 0 ? remove_background(stack, wide) : arr_to(stack, U16);
    size_t n = arr_count(image);
    const u16 *v = image.p;

    /* the reference spot and the gaussian that fits it */
    Mt random;
    mt_seed(&random, s->seed);
    r.reference = reference_spot(image, r.spots, s->scale, s->spot_radius, s->alpha, &random);
    u64 total = 0;
    for (size_t i = 0; i < arr_count(r.reference); i++) total += ((u16 *)r.reference.p)[i];
    if (total == 0) goto done;
    r.fit = fit_spot(r.reference, s->scale, s->spot_radius);
    if (r.fit.status <= 0) fail("dense regions: no gaussian could be fitted to the reference spot");

    /* dense regions: connected pixels brighter than beta x the brightest pixel of the median spot */
    Arr median = reference_spot(image, r.spots, s->scale, s->spot_radius, 0.5, &random);
    u16 peak = 0;
    for (size_t i = 0; i < arr_count(median); i++) peak = MAX(peak, ((u16 *)median.p)[i]);
    arr_free(&median);
    r.region_threshold = (i64)((double)peak * s->beta);
    (void)n;
    Places bright = places_above(v, NULL, image.d, (size_t)image.h * (size_t)image.w, (double)r.region_threshold, "dense regions: too many bright pixels");
    if (bright.n == 0) { mem_free(bright.v); goto done; }
    int *group = NEW_RAW(int, bright.n);
    int labels = sparse_groups(bright.v, bright.n, image.h, image.w, group);

    /* size, box and mean brightness of each; only those of 2 pixels and more are decomposed */
    DenseRegion *all = NEW(DenseRegion, labels);
    u64 *sums = NEW(u64, labels);
    for (int k = 0; k < labels; k++) { all[k].box[0] = image.d; all[k].box[1] = image.h; all[k].box[2] = image.w; }
    size_t plane = (size_t)image.h * (size_t)image.w;
    for (int b = 0; b < bright.n; b++) {
        size_t i = bright.v[b];
        DenseRegion *g = &all[group[b] - 1];
        int at[3] = { (int)(i / plane), (int)(i % plane / (size_t)image.w), (int)(i % (size_t)image.w) };
        for (int a = 0; a < 3; a++) { g->box[a] = MIN(g->box[a], at[a]); g->box[3 + a] = MAX(g->box[3 + a], at[a] + 1); }
        g->area++;
        sums[group[b] - 1] += v[i];
    }
    mem_free(group); mem_free(bright.v);
    int count = 0, largest = 0;
    for (int k = 0; k < labels; k++) if (all[k].area >= 2) {
        all[k].mean = (double)sums[k] / (double)all[k].area;
        all[count++] = all[k];
    }
    mem_free(sums);
    if (count == 0) { mem_free(all); goto done; }

    /* the spots outside the boxes of the regions stay as they are */
    Table outside = table_new(spots.n, 3);
    outside.n = 0;
    for (int i = 0; i < spots.n; i++) {
        const i64 *p = r.spots.v + (size_t)i * 3;
        bool in = false;
        for (int k = 0; k < count && !in; k++) {
            const int *b = all[k].box;
            in = p[0] >= b[0] && p[0] < b[3] && p[1] >= b[1] && p[1] < b[4] && p[2] >= b[2] && p[2] < b[5];
        }
        if (!in) memcpy(outside.v + (size_t)outside.n++ * 3, p, sizeof(i64) * 3);
    }
    for (int k = 0; k < count; k++) for (int a = 0; a < 3; a++) largest = MAX(largest, all[k].box[3 + a] - all[k].box[a]);

    /* gaussians in the regions */
    MixJob j;
    memset(&j, 0, sizeof j);
    j.image = image; j.regions = all;
    j.vz = s->scale[0]; j.vyx = s->scale[2];
    j.factor = r.fit.amplitude / (j.vyx * j.vyx * j.vz);
    j.background = r.fit.background;
    if (j.background < 0) fail("dense regions: the fitted background is negative");
    j.size_z = (i64)ceil((double)(largest + 1) * j.vz);
    j.size_yx = (i64)ceil((double)(largest + 1) * j.vyx);
    double *table_z = erf_table(j.size_z, j.vz, r.fit.sigma_z), *table_yx = erf_table(j.size_yx, j.vyx, r.fit.sigma_yx);
    j.table_z = table_z; j.table_yx = table_yx;
    j.found = NEW(Floats, count);
    parallel_for(count, mix_region, &j);

    /* the new spots (cut to whole pixels) after the ones outside; one row per region */
    int inside = 0;
    for (int k = 0; k < count; k++) inside += j.found[k].n / 3;
    if (outside.n + inside < spots.n) log_line("dense regions: fewer spots after the decomposition (%d) than before (%d)", outside.n + inside, spots.n);
    mem_free(r.spots.v); mem_free(r.regions.v);
    r.spots = table_new(outside.n + inside, 3);
    r.regions = table_new(count, 7);
    memcpy(r.spots.v, outside.v, sizeof(i64) * 3 * (size_t)outside.n);
    i64 *o = r.spots.v + (size_t)outside.n * 3;
    for (int k = 0; k < count; k++) {
        const Floats *f = &j.found[k];
        const int *b = all[k].box;
        for (int g = 0; g < f->n / 3; g++, o += 3) {
            o[0] = (i64)((double)f->v[g * 3] / j.vz + b[0]);
            o[1] = (i64)((double)f->v[g * 3 + 1] / j.vyx + b[1]);
            o[2] = (i64)((double)f->v[g * 3 + 2] / j.vyx + b[2]);
        }
        i64 *row = r.regions.v + (size_t)k * 7, *first = o - (size_t)(f->n / 3) * 3;
        row[0] = first[0]; row[1] = first[1]; row[2] = first[2];
        row[3] = f->n / 3; row[4] = all[k].area; row[5] = (i64)all[k].mean; row[6] = k;
        mem_free(f->v);
    }
    mem_free(outside.v); mem_free(j.found); mem_free(table_z); mem_free(table_yx); mem_free(all);
done:
    if (keep) r.denoised = image; else arr_free(&image);
    return r;
}

/* ---- in-focus planes (buddy.spots.detection.find_high_density_patch, find_focus) ------------------------- */
void densest_patch(Arr mask, int patch_h, int patch_w, int *best_y, int *best_x)
{
    int h = mask.h, w = mask.w;
    *best_y = *best_x = 0;
    if (h < 1 || w < 1) return;
    /* sum[y][x]: mask pixels above and left of (y, x), that row and column included */
    i64 *sum = NEW(i64, (size_t)h * (size_t)w), best = -1;
#define S(y, x) sum[(size_t)(y) * (size_t)w + (size_t)(x)]
    for (int y = 0; y < h; y++) {
        i64 row = 0;
        for (int x = 0; x < w; x++) {
            row += arr_get(mask, (size_t)y * (size_t)w + (size_t)x) > 0;
            S(y, x) = row + (y ? S(y - 1, x) : 0);
        }
    }
    for (int y = 0; y < h - patch_h; y++) for (int x = 0; x < w - patch_w; x++) {
        int y2 = y + patch_h, x2 = x + patch_w;
        i64 s = S(y2 - 1, x2 - 1);
        if (y > 0) s -= S(y - 1, x2 - 1);
        if (x > 0) s -= S(y2 - 1, x - 1);
        if (y > 0 && x > 0) s += S(y - 1, x - 1);
        if (s > best) { best = s; *best_y = y; *best_x = x; }
    }
#undef S
    mem_free(sum);
}

typedef struct { Arr stack; int y0, x0, rows, cols; double *projected; } FocusJob;

/* bigfish compute_focus of one plane of the patch: every pixel against the mean of the 31 x 31 pixels around it
   (edges mirrored; the mean is summed in the order of scipy.ndimage.convolve); the largest ratio of the plane */
static void focus_plane(void *ctx, int z)
{
    FocusJob *j = ctx;
    enum { REACH = 15, SIZE = 31 };
    check_cancel();
    int rows = j->rows, cols = j->cols, pw = cols + 2 * REACH;
    const u16 *plane = arr_plane(j->stack, z);
    double *pad = NEW_RAW(double, (size_t)(rows + 2 * REACH) * (size_t)pw), *mean = NEW_RAW(double, cols);
    for (int y = -REACH; y < rows + REACH; y++) for (int x = -REACH; x < cols + REACH; x++)
        pad[(size_t)(y + REACH) * (size_t)pw + (size_t)(x + REACH)] =
            plane[(size_t)(j->y0 + edge_index(y, rows, EDGE_REFLECT)) * (size_t)j->stack.w + (size_t)(j->x0 + edge_index(x, cols, EDGE_REFLECT))];
    double weight = 1.0 / (SIZE * SIZE), best = -INFINITY;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) mean[x] = 0;
        for (int ky = 0; ky < SIZE; ky++) {
            const double *row = pad + (size_t)(y + ky) * (size_t)pw;
            for (int kx = 0; kx < SIZE; kx++) { const double *a = row + kx; for (int x = 0; x < cols; x++) mean[x] += a[x] * weight; }
        }
        const double *centre = pad + (size_t)(y + REACH) * (size_t)pw + REACH;
        for (int x = 0; x < cols; x++) {
            double v = centre[x], m = mean[x];
            double focus = v >= m ? (m > 0 ? v / m : 1) : (v > 0 ? m / v : 1);
            if (focus > best) best = focus;
        }
    }
    j->projected[z] = best;
    mem_free(pad); mem_free(mean);
}

/* solves the 3 x 3 system a x = b (a and b are destroyed) */
static void solve3(double a[3][3], double b[3], double x[3])
{
    for (int c = 0; c < 3; c++) {
        int best = c;
        for (int r = c + 1; r < 3; r++) if (fabs(a[r][c]) > fabs(a[best][c])) best = r;
        for (int k = 0; k < 3; k++) { double t = a[c][k]; a[c][k] = a[best][k]; a[best][k] = t; }
        double t = b[c]; b[c] = b[best]; b[best] = t;
        for (int r = c + 1; r < 3; r++) {
            double f = a[r][c] / a[c][c];
            for (int k = c; k < 3; k++) a[r][k] -= f * a[c][k];
            b[r] -= f * b[c];
        }
    }
    for (int c = 2; c >= 0; c--) {
        double t = b[c];
        for (int k = c + 1; k < 3; k++) t -= a[c][k] * x[k];
        x[c] = t / a[c][c];
    }
}

/* the parabola through the 16 values v (least squares), at the positions from..to-1 */
static void parabola_fit(const double *v, int from, int to, double *out)
{
    double a[3][3] = {{0}}, b[3] = {0}, c[3];
    for (int i = 0; i < 16; i++) {
        double t = i - 7.5, p[3] = { 1, t, t * t };
        for (int r = 0; r < 3; r++) { b[r] += p[r] * v[i]; for (int k = 0; k < 3; k++) a[r][k] += p[r] * p[k]; }
    }
    solve3(a, b, c);
    for (int i = from; i < to; i++) { double t = i - 7.5; out[i - from] = c[0] + c[1] * t + c[2] * t * t; }
}

/* scipy.signal.savgol_filter(v, 16, 2): each value becomes the parabola fitted to the 16 values around it;
   the first and last 8 values come from the parabola of the first and last 16 */
static void smooth_16(const double *v, int n, double *out)
{
    enum { WINDOW = 16 };
    double a[3][3] = {{0}}, b[3] = { 1, 0, 0 }, c[3], coef[WINDOW];
    for (int i = 0; i < WINDOW; i++) {
        double t = 7.5 - i, p[3] = { 1, t, t * t };
        for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) a[r][k] += p[r] * p[k];
    }
    solve3(a, b, c);
    for (int i = 0; i < WINDOW; i++) { double t = 7.5 - i; coef[i] = c[0] + c[1] * t + c[2] * t * t; }
    for (int i = 8; i < n - 8; i++) {
        double sum = v[i + 8] * coef[0];
        for (int k = 0; k < WINDOW - 1; k++) sum += v[i - 7 + k] * coef[WINDOW - 1 - k];
        out[i] = sum;
    }
    parabola_fit(v, 0, 8, out);
    parabola_fit(v + n - WINDOW, 8, 16, out + n - 8);
}

Focus find_focus(Arr stack, int patch_y, int patch_x, int patch_h, int patch_w)
{
    need_u16(stack, "focus");
    int n = stack.d;
    if (n < 16) fail("focus: the stack needs at least 16 planes, it has %d", n);
    FocusJob j = { stack, CLAMP(patch_y, 0, stack.h), CLAMP(patch_x, 0, stack.w), 0, 0, NEW(double, n) };
    j.rows = CLAMP(patch_y + patch_h, j.y0, stack.h) - j.y0;
    j.cols = CLAMP(patch_x + patch_w, j.x0, stack.w) - j.x0;
    if (j.rows < 1 || j.cols < 1) fail("focus: the patch is outside the image");
    parallel_for(n, focus_plane, &j);

    Focus f;
    memset(&f, 0, sizeof f);
    f.n = n;
    f.projected = j.projected;
    f.smoothed = NEW(double, n);
    smooth_16(f.projected, n, f.smoothed);

    /* the steepest rise and fall of the smoothed curve, with some planes added below and above */
    int rise = 0, fall = 0;
    for (int i = 1; i < n - 1; i++) {
        double step = f.smoothed[i + 1] - f.smoothed[i];
        if (step > f.smoothed[rise + 1] - f.smoothed[rise]) rise = i;
        if (step < f.smoothed[fall + 1] - f.smoothed[fall]) fall = i;
    }
    int first = MIN(rise, fall) - 5, last = MAX(rise, fall) + 10;
    f.at_edge = first < 0 || last > n;
    f.ifx_1 = MAX(first, 0);
    f.ifx_2 = MIN(last, n);
    for (int i = 1; i < n; i++) if (f.smoothed[i] > f.smoothed[f.z_max_focus]) f.z_max_focus = i;
    return f;
}

/* ---- memory of the results ---------------------------------------------------------------------------- */
void curve_free(ThresholdCurve *c) { mem_free(c->threshold); mem_free(c->count); memset(c, 0, sizeof *c); c->chosen = NAN; }
void focus_free(Focus *f) { mem_free(f->projected); mem_free(f->smoothed); f->projected = f->smoothed = NULL; }

void detection_free(Detection *d)
{
    mem_free(d->spots.v); d->spots.v = NULL; d->spots.n = 0;
    curve_free(&d->curve);
    arr_free(&d->log); arr_free(&d->maxima);
}

void decomposition_free(Decomposition *d)
{
    mem_free(d->spots.v); d->spots.v = NULL; d->spots.n = 0;
    mem_free(d->regions.v); d->regions.v = NULL; d->regions.n = 0;
    arr_free(&d->reference); arr_free(&d->denoised);
}
