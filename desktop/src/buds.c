/* buds.c - see buds.h. Sums are taken in the order and precision NumPy uses, so that the tables come out the same. */
#include "buds.h"
#include "imgproc.h"
double cuda_multiplications(void);                             /* cuda.c */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CROP 192
#define DOT_SIGMA 4.0
#define SNAP_FRAC 0.6
#define MIN_BUD_PX 15
#define CLOSE_CALL 0.15
#define UNCLAIMED_BUD_P 0.8
#define LEFT_OUT_GAP 10
#define LEFT_OUT_TAKEN 0.25
#define BORDERLINE 0.1
#define LIGHT_MIN_CONSISTENCY 0.9
#define BATCH 8

static const struct { const char *name, *file; bool uses_ash; } MODELS[] = {
    {"DIC_DAPI_only", "bud_model_DIC_DAPI_only_v2.pt", false},
    {"with_ASH1CLB2", "bud_model_with_ASH1CLB2_v2.pt", true},
};

const char *bud_model_file(const char *name)
{
    for (int i = 0; i < COUNT(MODELS); i++) if (str_eq(name, MODELS[i].name)) return MODELS[i].file;
    return NULL;
}

BudModel bud_model_load(const char *name, const char *weights_file)
{
    BudModel m = {.cut_off = 0.5, .snap = true, .dic_rotation = -1};
    int which = -1;
    for (int i = 0; i < COUNT(MODELS); i++) if (str_eq(name, MODELS[i].name)) which = i;
    if (which < 0) fail("unknown bud model '%s', choose DIC_DAPI_only or with_ASH1CLB2", name);
    snprintf(m.name, sizeof m.name, "%s", name);
    m.uses_ash = MODELS[which].uses_ash;
    Weights *w = weights_load(weights_file);
    m.net = net_bud(w, name);
    if (m.net->channels[0] != (m.uses_ash ? 4 : 3)) fail("%s does not hold the weights of the bud model '%s'", weights_file, name);
    return m;
}

/* ---- sums as NumPy takes them ----------------------------------------------------------------------- */
#define PAIRWISE(T, NAME) \
static T NAME(const T *a, size_t n) \
{ \
    if (n < 8) { T s = 0; for (size_t i = 0; i < n; i++) s += a[i]; return s; } \
    if (n <= 128) { \
        T r[8]; \
        for (int j = 0; j < 8; j++) r[j] = a[j]; \
        size_t i; \
        for (i = 8; i < n - n % 8; i += 8) for (int j = 0; j < 8; j++) r[j] += a[i + (size_t)j]; \
        T s = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); \
        for (; i < n; i++) s += a[i]; \
        return s; \
    } \
    size_t half = n / 2; \
    half -= half % 8; \
    return NAME(a, half) + NAME(a + half, n - half); \
}
PAIRWISE(float, sum_f32)
PAIRWISE(double, sum_f64)

/* ---- lighting direction of the DIC image -------------------------------------------------------------- */
void dic_light_direction(const float *dic, const i32 *cells, int h, int w, double *angle, double *consistency, int *n_cells)
{
    size_t n = (size_t)h * (size_t)w;
    i32 top = max_label(cells, n);
    int (*box)[4] = mem_raw(sizeof(int[4]) * ((size_t)top + 1));
    for (i32 l = 0; l <= top; l++) { box[l][0] = h; box[l][1] = w; box[l][2] = 0; box[l][3] = 0; }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = cells[(size_t)y * (size_t)w + (size_t)x];
        if (l <= 0) continue;
        if (y < box[l][0]) box[l][0] = y;
        if (x < box[l][1]) box[l][1] = x;
        if (y >= box[l][2]) box[l][2] = y + 1;
        if (x >= box[l][3]) box[l][3] = x + 1;
    }
    double my = 0, mx = 0;
    int count = 0;
    for (i32 l = 1; l <= top && count < 300; l++) {
        if (box[l][2] == 0) continue;
        int y0 = MAX(box[l][0] - 4, 0), x0 = MAX(box[l][1] - 4, 0), y1 = MIN(box[l][2] + 4, h), x1 = MIN(box[l][3] + 4, w);
        int bh = y1 - y0, bw = x1 - x0;
        size_t bn = (size_t)bh * (size_t)bw;
        u8 *m = NEW(u8, bn), *m2 = NEW(u8, bn);
        for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) m[(size_t)y * (size_t)bw + (size_t)x] = cells[(size_t)(y + y0) * (size_t)w + (size_t)(x + x0)] == l;
        for (int it = 0; it < 3; it++) {
            for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
                size_t i = (size_t)y * (size_t)bw + (size_t)x;
                m2[i] = m[i] || (y > 0 && m[i - (size_t)bw]) || (y < bh - 1 && m[i + (size_t)bw]) || (x > 0 && m[i - 1]) || (x < bw - 1 && m[i + 1]);
            }
            u8 *t = m; m = m2; m2 = t;
        }
        size_t k = 0;
        for (size_t i = 0; i < bn; i++) k += m[i];
        if (k >= 500) {
            float *v = NEW_RAW(float, k);
            double *a = NEW_RAW(double, k), *b = NEW_RAW(double, k);
            double sy = 0, sx = 0;
            size_t q = 0;
            for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) if (m[(size_t)y * (size_t)bw + (size_t)x]) {
                v[q++] = dic[(size_t)(y + y0) * (size_t)w + (size_t)(x + x0)];
                sy += y; sx += x;
            }
            float mean = sum_f32(v, k) / (float)k;
            sy /= (double)k; sx /= (double)k;
            q = 0;
            for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) if (m[(size_t)y * (size_t)bw + (size_t)x]) {
                double in = (double)(float)(v[q] - mean), dy = y - sy, dx = x - sx, r = hypot(dy, dx) + 1e-06;
                a[q] = in * dy / r; b[q] = in * dx / r;
                q++;
            }
            double vy = sum_f64(a, k) / (double)k, vx = sum_f64(b, k) / (double)k, len = sqrt(vy * vy + vx * vx) + 1e-09;
            my += vy / len; mx += vx / len;
            count++;
            mem_free(v); mem_free(a); mem_free(b);
        }
        mem_free(m); mem_free(m2);
    }
    mem_free(box);
    *n_cells = count;
    if (!count) { *angle = NAN; *consistency = 0; return; }
    my /= count; mx /= count;
    *angle = atan2(my, mx) * (180.0 / M_PI);
    *consistency = sqrt(my * my + mx * mx);
}

/* quarter turns that bring the lighting to the direction the model was trained with (135 degrees) */
int rotation_to_reference(double angle)
{
    if (isnan(angle)) return 0;
    static const double turn[4] = {0, -90, 180, 90};        /* what 0-3 quarter turns do to the measured angle */
    int best = 0;
    double best_error = INFINITY;
    for (int k = 0; k < 4; k++) {
        double e = fmod(angle + turn[k] - 135.0 + 180.0, 360.0);
        if (e < 0) e += 360.0;
        e = fabs(e - 180.0);
        if (e < best_error) { best_error = e; best = k; }
    }
    return best;
}

/* ---- the network on every cell ------------------------------------------------------------------------ */
typedef struct {
    i32 label;
    float p[3];
    i32 *pixels; float *prob; int n;       /* where the bud map is above 0.1, in reading order */
    i32 *claim; int n_claim;
    double strength, margin;
    bool accepted, snapped;
} Cell;

static void normalise(const float *in, const u8 *valid, size_t n, float *out)
{
    float *vals = NEW_RAW(float, n ? n : 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) if (valid[i]) vals[k++] = in[i];
    if (!k) { memcpy(vals, in, n * sizeof(float)); k = n; }
    double low = quantile_f32(vals, k, 0.5 / 100.0), high = quantile_f32(vals, k, 99.8 / 100.0);
    float lowf = (float)low, den = (float)MAX(high - low, 1e-06);
    for (size_t i = 0; i < n; i++) { float v = (in[i] - lowf) / den; out[i] = !valid[i] ? 0 : v < -1 ? -1 : v > 3 ? 3 : v; }
    mem_free(vals);
}

static void pad_to(const float *in, int ih, int iw, float *out, int h, int w)
{
    memset(out, 0, (size_t)h * (size_t)w * sizeof(float));
    for (int y = 0; y < MIN(h, ih); y++) memcpy(out + (size_t)y * (size_t)w, in + (size_t)y * (size_t)iw, (size_t)MIN(w, iw) * sizeof(float));
}

/* np.rot90(a, k): where pixel (y, x) of the turned crop comes from */
static inline void turned(int k, int y, int x, int *sy, int *sx)
{
    const int e = CROP - 1;
    switch (k & 3) {
    case 0: *sy = y; *sx = x; break;
    case 1: *sy = x; *sx = e - y; break;
    case 2: *sy = e - y; *sx = e - x; break;
    default: *sy = e - x; *sx = y; break;
    }
}

/* One batch of cells: the crops are made and the answers of the network read on all cores, a cell per task. */
typedef struct {
    const float *const *image; const i32 *cells; int h, w, k, nc, first, b;
    const i32 *labels; const double *sy, *sx, *area;
    float *in; int (*corner)[2];
    const Map *o; Cell *out;
} Batch;
static void batch_crop(void *ctx, int j)
{
    Batch *t = ctx;
    const float *const *image = t->image; const i32 *cells = t->cells, *labels = t->labels; const double *sy = t->sy, *sx = t->sx, *area = t->area;
    int h = t->h, w = t->w, k = t->k, nc = t->nc, first = t->first, b = t->b;
    float *in = t->in; int (*corner)[2] = t->corner;
    const size_t cn = (size_t)CROP * CROP;
    float *crop = NEW_RAW(float, cn * (size_t)nc);
        i32 l = labels[first + j];
        double cy = sy[l] / area[l], cx = sx[l] / area[l];
        int y0 = (int)cy - CROP / 2, x0 = (int)cx - CROP / 2;
        corner[j][0] = y0; corner[j][1] = x0;
        double dy = 0, dx = 0, dn = 0;
        for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++) {
            int yy = y + y0, xx = x + x0;
            if (yy >= 0 && yy < h && xx >= 0 && xx < w && cells[(size_t)yy * (size_t)w + (size_t)xx] == l) { dy += y; dx += x; dn++; }
        }
        if (dn > 0) { dy /= dn; dx /= dn; } else { dy = cy - y0; dx = cx - x0; }
        /* channels: DIC, DAPI, a dot on the cell, (ASH1/CLB2) */
        for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++) {
            int yy = y + y0, xx = x + x0;
            bool inside = yy >= 0 && yy < h && xx >= 0 && xx < w;
            size_t at = (size_t)yy * (size_t)w + (size_t)xx;
            float *c = crop + ((size_t)y * CROP + (size_t)x) * (size_t)nc;
            c[0] = inside ? image[0][at] : 0;
            c[1] = inside ? image[1][at] : 0;
            c[2] = (float)exp(-((y - dy) * (y - dy) + (x - dx) * (x - dx)) / (2 * DOT_SIGMA * DOT_SIGMA));
            if (nc == 4) c[3] = inside ? image[2][at] : 0;
        }
        /* the crop turned to the reference lighting, and its mirror image over the other diagonal */
        float *a = in + (size_t)j * cn * (size_t)nc, *a2 = in + (size_t)(b + j) * cn * (size_t)nc;
        for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++) {
            int ty, tx;
            turned(k, y, x, &ty, &tx);
            memcpy(a + ((size_t)y * CROP + (size_t)x) * (size_t)nc, crop + ((size_t)ty * CROP + (size_t)tx) * (size_t)nc, (size_t)nc * sizeof(float));
        }
        for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++)
            memcpy(a2 + ((size_t)y * CROP + (size_t)x) * (size_t)nc, a + ((size_t)(CROP - 1 - x) * CROP + (size_t)(CROP - 1 - y)) * (size_t)nc, (size_t)nc * sizeof(float));
    mem_free(crop);
}
static void batch_read(void *ctx, int j)
{
    Batch *t = ctx;
    int h = t->h, w = t->w, k = t->k, first = t->first, b = t->b;
    const i32 *labels = t->labels; int (*corner)[2] = t->corner; const Map *o = t->o; Cell *out = t->out;
    const size_t cn = (size_t)CROP * CROP;
    const int big = 2 * CROP;
    float *bm = NEW_RAW(float, cn), *sg = NEW_RAW(float, (size_t)big * big);
        Cell *c = &out[first + j];
        c->label = labels[first + j];
        c->margin = INFINITY;
        const float *m1 = o[0].v + (size_t)j * big * big * 2, *m2 = o[0].v + (size_t)(b + j) * big * big * 2;
        for (int y = 0; y < big; y++) for (int x = 0; x < big; x++) {
            float s1 = 1 / (1 + expf(-m1[((size_t)y * big + (size_t)x) * 2]));
            float s2 = 1 / (1 + expf(-m2[((size_t)(big - 1 - x) * big + (size_t)(big - 1 - y)) * 2]));
            sg[(size_t)y * big + (size_t)x] = (s1 + s2) / 2;
        }
        for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++)
            bm[(size_t)y * CROP + (size_t)x] = (sg[(size_t)(2 * y) * big + (size_t)(2 * x)] + sg[(size_t)(2 * y) * big + (size_t)(2 * x + 1)]
                                              + sg[(size_t)(2 * y + 1) * big + (size_t)(2 * x)] + sg[(size_t)(2 * y + 1) * big + (size_t)(2 * x + 1)]) / 4;
        float p[2][3];
        for (int r = 0; r < 2; r++) {
            const float *z = o[1].v + (size_t)(r ? b + j : j) * 3;
            float mx = MAX(z[0], MAX(z[1], z[2])), e[3], s = 0;
            for (int q = 0; q < 3; q++) { e[q] = expf(z[q] - mx); s += e[q]; }
            for (int q = 0; q < 3; q++) p[r][q] = e[q] / s;
        }
        for (int q = 0; q < 3; q++) c->p[q] = (p[0][q] + p[1][q]) / 2;
        /* back to the frame of the image */
        int y0 = corner[j][0], x0 = corner[j][1], cap = 0;
        for (int pass = 0; pass < 2; pass++) {
            int q = 0;
            for (int y = 0; y < CROP; y++) for (int x = 0; x < CROP; x++) {
                int ty, tx;
                turned(4 - k, y, x, &ty, &tx);
                float v = bm[(size_t)ty * CROP + (size_t)tx];
                int yy = y + y0, xx = x + x0;
                if (!(v > 0.1f) || yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
                if (pass) { c->pixels[q] = yy * w + xx; c->prob[q] = v; }
                q++;
            }
            if (!pass) { cap = q; c->pixels = NEW(i32, cap + 1); c->prob = NEW(float, cap + 1); }
            c->n = q;
        }
    mem_free(bm); mem_free(sg);
}

static Cell *predict_cells(const BudModel *m, const float *image[3], const i32 *cells, int h, int w, int k, int *count)
{
    size_t n = (size_t)h * (size_t)w;
    int nc = m->uses_ash ? 4 : 3;
    i32 top = max_label(cells, n);
    double *sy = NEW(double, (size_t)top + 1), *sx = NEW(double, (size_t)top + 1), *area = NEW(double, (size_t)top + 1);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = cells[(size_t)y * (size_t)w + (size_t)x];
        if (l > 0) { sy[l] += y; sx[l] += x; area[l]++; }
    }
    int nl = 0;
    for (i32 l = 1; l <= top; l++) nl += area[l] > 0;
    Cell *out = NEW(Cell, nl + 1);
    i32 *labels = NEW(i32, nl + 1);
    nl = 0;
    for (i32 l = 1; l <= top; l++) if (area[l] > 0) labels[nl++] = l;

    const size_t cn = (size_t)CROP * CROP;
    float *in = NEW_RAW(float, 2 * BATCH * cn * (size_t)nc);
    int corner[BATCH][2];
    double net_seconds = 0, tic_all = now(), work0 = cuda_multiplications();
    for (int first = 0; first < nl; first += BATCH) {
        check_cancel();
        int b = MIN(BATCH, nl - first);
        Map o[4];
        Batch t = { image, cells, h, w, k, nc, first, b, labels, sy, sx, area, in, corner, o, out };
        parallel_for(b, batch_crop, &t);
        double tic_net = now();
        nn_run(m->net, in, 2 * b, CROP, CROP, o);
        net_seconds += now() - tic_net;
        parallel_for(b, batch_read, &t);
        for (int i = 0; i < m->net->n_out; i++) mem_free(o[i].v);
    }
    log_line("..bud model: %d cells in %.1f s (network %.1f s, %s)", nl, now() - tic_all, net_seconds, nn_backend());
    if (cuda_multiplications() > work0) log_line("....the card did %.0f billion multiplications for it", (cuda_multiplications() - work0) / 1e9);
    mem_free(in); mem_free(labels); mem_free(sy); mem_free(sx); mem_free(area);
    *count = nl;
    return out;
}

/* ---- from bud maps to mother-bud pairs ------------------------------------------------------------------ */
/* the largest (by summed probability) connected part of the pixels above 0.5 is what the cell claims as its bud */
static void make_claim(Cell *c, int w)
{
    c->claim = NULL; c->n_claim = 0; c->strength = 0;
    int ns = 0;
    for (int i = 0; i < c->n; i++) ns += c->prob[i] > 0.5f;
    if (ns < MIN_BUD_PX) return;
    int y0 = INT32_MAX, x0 = INT32_MAX, y1 = -1, x1 = -1;
    for (int i = 0; i < c->n; i++) if (c->prob[i] > 0.5f) {
        int y = c->pixels[i] / w, x = c->pixels[i] % w;
        y0 = MIN(y0, y); x0 = MIN(x0, x); y1 = MAX(y1, y); x1 = MAX(x1, x);
    }
    int bh = y1 - y0 + 1, bw = x1 - x0 + 1;
    u8 *canvas = NEW(u8, (size_t)bh * (size_t)bw);
    i32 *parts = NEW(i32, (size_t)bh * (size_t)bw);
    for (int i = 0; i < c->n; i++) if (c->prob[i] > 0.5f) canvas[(size_t)(c->pixels[i] / w - y0) * (size_t)bw + (size_t)(c->pixels[i] % w - x0)] = 1;
    int np = label_mask(canvas, 1, bh, bw, false, parts);
    double *weight = NEW(double, (size_t)np + 1);
#define PART(i) parts[(size_t)(c->pixels[i] / w - y0) * (size_t)bw + (size_t)(c->pixels[i] % w - x0)]
    for (int i = 0; i < c->n; i++) if (c->prob[i] > 0.5f) weight[PART(i)] += (double)c->prob[i];
    int best = 1;
    for (int p = 2; p <= np; p++) if (weight[p] > weight[best]) best = p;
    int nb = 0;
    for (int i = 0; i < c->n; i++) if (c->prob[i] > 0.5f && PART(i) == best) nb++;
    if (nb >= MIN_BUD_PX) {
        c->claim = NEW(i32, nb);
        float *pr = NEW(float, nb);
        for (int i = 0; i < c->n; i++) if (c->prob[i] > 0.5f && PART(i) == best) { c->claim[c->n_claim] = c->pixels[i]; pr[c->n_claim++] = c->prob[i]; }
        c->strength = (double)c->p[1] * (double)(float)(sum_f32(pr, (size_t)nb) / (float)nb);
        mem_free(pr);
    }
#undef PART
    mem_free(canvas); mem_free(parts); mem_free(weight);
}

static int by_i32(const void *a, const void *b) { i32 x = *(const i32 *)a, y = *(const i32 *)b; return (x > y) - (x < y); }

typedef struct { i32 *start, *pix; i32 top; } PixelsOf;        /* the pixels of label l: pix[start[l] .. start[l + 1]) */
static PixelsOf pixels_of(const i32 *cells, size_t n)
{
    PixelsOf p = {NULL, NEW_RAW(i32, n ? n : 1), max_label(cells, n)};
    p.start = NEW(i32, (size_t)p.top + 2);
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) p.start[cells[i] + 1]++;
    for (i32 l = 1; l <= p.top; l++) p.start[l + 1] += p.start[l];
    i32 *fill = NEW_RAW(i32, (size_t)p.top + 2);
    memcpy(fill, p.start, ((size_t)p.top + 2) * sizeof(i32));
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) p.pix[fill[cells[i]]++] = (i32)i;
    mem_free(fill);
    return p;
}

/* fraction of the pixels of label l that are marked */
static double covered(const PixelsOf *p, i32 l, const u8 *mark)
{
    int k = 0, size = p->start[l + 1] - p->start[l];
    for (i32 i = p->start[l]; i < p->start[l + 1]; i++) k += mark[p->pix[i]];
    return size ? (double)k / size : 0;
}

static void add_flag(BudResult *r, int *cap, i32 label, const char *kind, const char *reason, const int box[4])
{
    if (r->n_flags == *cap) { int c = *cap ? *cap * 2 : 16; r->flags = mem_grow(r->flags, sizeof(BudFlag) * (size_t)*cap, sizeof(BudFlag) * (size_t)c); *cap = c; }
    BudFlag *f = &r->flags[r->n_flags++];
    f->label = label;
    snprintf(f->flag, sizeof f->flag, "%s", kind);
    snprintf(f->reason, sizeof f->reason, "%s", reason);
    f->y0 = box[0]; f->x0 = box[1]; f->y1 = box[2]; f->x1 = box[3];
}

/* Buds that the clean-up dropped, because they have no nucleus yet. Which of the dropped objects may be one: inside the image,
   not (partly) given to a mother already, and with a cell without a bud within LEFT_OUT_GAP px. The model judges those. */
static void flag_left_out(const BudModel *m, const float *image[3], const i32 *left_out, const i32 *cells, const u8 *has_bud, BudResult *r, int *cap)
{
    int h = r->h, w = r->w;
    size_t n = (size_t)h * (size_t)w;
    PixelsOf po = pixels_of(left_out, n);
    i32 *objects = NEW(i32, n), *beside = NEW(i32, (size_t)po.top + 2);
    int (*box)[4] = mem_raw(sizeof(int[4]) * ((size_t)po.top + 2));
    int asked = 0, like = 0;
    for (i32 l = 1; l <= po.top; l++) {
        const i32 *pix = po.pix + po.start[l];
        int size = po.start[l + 1] - po.start[l], on_bud = 0, on_cell = 0;
        if (!size) continue;
        int y0 = h, x0 = w, y1 = 0, x1 = 0;
        for (int i = 0; i < size; i++) {
            int y = pix[i] / w, x = pix[i] % w;
            y0 = MIN(y0, y); x0 = MIN(x0, x); y1 = MAX(y1, y + 1); x1 = MAX(x1, x + 1);
            on_bud += r->bud_masks[pix[i]] == BUD; on_cell += cells[pix[i]] > 0;
        }
        if (y0 == 0 || x0 == 0 || y1 >= h || x1 >= w) continue;
        if ((double)on_bud / size >= LEFT_OUT_TAKEN || (double)on_cell / size > 0.5) continue;
        /* the closest cell without a bud, the lowest number when two are equally far */
        int best = LEFT_OUT_GAP * LEFT_OUT_GAP + 1;
        i32 cell = 0;
        for (int i = 0; i < size; i++) {
            int y = pix[i] / w, x = pix[i] % w;
            if (left_out[pix[i] - 1] == l && left_out[pix[i] + 1] == l && left_out[pix[i] - w] == l && left_out[pix[i] + w] == l) continue;
            for (int yy = MAX(y - LEFT_OUT_GAP, 0); yy <= MIN(y + LEFT_OUT_GAP, h - 1); yy++) for (int xx = MAX(x - LEFT_OUT_GAP, 0); xx <= MIN(x + LEFT_OUT_GAP, w - 1); xx++) {
                size_t at = (size_t)yy * (size_t)w + (size_t)xx;
                i32 c = r->cell_masks[at];
                int d = (yy - y) * (yy - y) + (xx - x) * (xx - x);
                if (c <= 0 || has_bud[c] || left_out[at] == l) continue;
                if (d < best || (d == best && c < cell)) { best = d; cell = c; }
            }
        }
        if (!cell) continue;
        beside[l] = cell;
        box[l][0] = y0; box[l][1] = x0; box[l][2] = y1; box[l][3] = x1;
        for (int i = 0; i < size; i++) objects[pix[i]] = l;
        asked++;
    }
    if (asked) {
        int nc;
        Cell *c = predict_cells(m, image, objects, h, w, r->rotation, &nc);
        for (int i = 0; i < nc; i++) {
            if ((double)c[i].p[2] >= UNCLAIMED_BUD_P) {
                char reason[96];
                snprintf(reason, sizeof reason, "beside cell %d: looks like a bud (P = %.2f), left out because it has no nucleus", beside[c[i].label], (double)c[i].p[2]);
                add_flag(r, cap, c[i].label, "bud without nucleus", reason, box[c[i].label]);
                like++;
            }
            mem_free(c[i].pixels); mem_free(c[i].prob);
        }
        mem_free(c);
        log_line("..%d object(s) without a nucleus beside a cell without a bud, %d look(s) like a bud", asked, like);
    }
    mem_free(objects); mem_free(beside); mem_free(box); mem_free(po.start); mem_free(po.pix);
}

BudResult buds_classify(const BudModel *m, const float *dic_in, int dic_h, int dic_w, const float *dapi_in, int dapi_h, int dapi_w,
                        const float *ash_in, int ash_h, int ash_w, const i32 *cells, const i32 *left_out, int h, int w)
{
    size_t n = (size_t)h * (size_t)w;
    if (m->uses_ash && !ash_in) fail("the 'with_ASH1CLB2' model needs the ASH1/CLB2 max projection");
    BudResult r = {.h = h, .w = w};

    /* the input images, normalised over the part the DIC image covers */
    float *dic = NEW_RAW(float, n), *dapi = NEW_RAW(float, n), *ash = NULL, *tmp = NEW_RAW(float, n);
    u8 *valid = NEW_RAW(u8, n);
    pad_to(dic_in, dic_h, dic_w, tmp, h, w);
    for (size_t i = 0; i < n; i++) valid[i] = tmp[i] != 0;
    normalise(tmp, valid, n, dic);
    pad_to(dapi_in, dapi_h, dapi_w, tmp, h, w);
    normalise(tmp, valid, n, dapi);
    mem_free(tmp); mem_free(valid);
    if (m->uses_ash) {
        size_t an = (size_t)ash_h * (size_t)ash_w;
        double low = quantile_f32(ash_in, an, 0.5 / 100.0), high = quantile_f32(ash_in, an, 99.8 / 100.0);
        float lowf = (float)low, den = (float)MAX(high - low, 1.0), *a = NEW_RAW(float, an ? an : 1);
        for (size_t i = 0; i < an; i++) {
            float v = (ash_in[i] - lowf) / den;
            v = log1pf(v < 0 ? 0 : v);
            a[i] = v < 0 ? 0 : v > 4 ? 4 : v;
        }
        ash = NEW_RAW(float, n);
        pad_to(a, ash_h, ash_w, ash, h, w);
        mem_free(a);
    }
    dic_light_direction(dic, cells, h, w, &r.light_angle, &r.light_consistency, &r.light_cells);
    if (m->dic_rotation >= 0) r.rotation = m->dic_rotation % 4;
    else {
        r.rotation = rotation_to_reference(r.light_angle);
        if (!(r.light_consistency >= LIGHT_MIN_CONSISTENCY))
            log_line("WARNING: ..DIC lighting direction unclear (angle %.0f deg, consistency %.2f, %d cells): turned by %d x 90 deg - check the bud result, or fix the turn "
                     "for this experiment with \"bud_classification\" -> \"dic_rotation\" (0-3) in the config file", r.light_angle, r.light_consistency, r.light_cells, r.rotation);
    }
    const float *image[3] = {dic, dapi, ash};
    int nc;
    Cell *c = predict_cells(m, image, cells, h, w, r.rotation, &nc);

    /* strongest claims first; a claim is refused when the cell itself, or its claim, mostly belongs to an accepted bud,
       or when the claim swallows an accepted mother */
    PixelsOf po = pixels_of(cells, n);
    for (int i = 0; i < nc; i++) make_claim(&c[i], w);
    int *order = NEW(int, nc + 1), no = 0;
    for (int i = 0; i < nc; i++) if (c[i].strength >= m->cut_off) {
        int at = no++;
        while (at > 0 && c[order[at - 1]].strength < c[i].strength) { order[at] = order[at - 1]; at--; }
        order[at] = i;
    }
    i32 *owner = NEW(i32, n);
    u8 *mark = NEW(u8, n);
    int *of_label = NEW(int, (size_t)po.top + 2);            /* label -> index in c, +1 */
    for (int i = 0; i < nc; i++) of_label[c[i].label] = i + 1;
    int *accepted = NEW(int, nc + 1), na = 0;
    for (int q = 0; q < no; q++) {
        Cell *x = &c[order[q]];
        int own = 0, size = po.start[x->label + 1] - po.start[x->label];
        for (i32 i = po.start[x->label]; i < po.start[x->label + 1]; i++) own += owner[po.pix[i]] > 0;
        if ((double)own / size > 0.5) continue;
        int taken = 0;
        for (int i = 0; i < x->n_claim; i++) taken += owner[x->claim[i]] > 0;
        if ((double)taken / x->n_claim > 0.5) {
            i32 best = 0; int best_n = 0;                    /* the most frequent owner, the smallest label on a tie */
            for (int a = 0; a < na; a++) {
                i32 l = c[accepted[a]].label; int k = 0;
                for (int i = 0; i < x->n_claim; i++) k += owner[x->claim[i]] == l;
                if (k > best_n || (k == best_n && k > 0 && l < best)) { best_n = k; best = l; }
            }
            Cell *win = &c[of_label[best] - 1];
            win->margin = MIN(win->margin, win->strength - x->strength);
            continue;
        }
        for (int i = 0; i < x->n_claim; i++) mark[x->claim[i]] = 1;
        bool swallows = false;
        for (int a = 0; a < na && !swallows; a++) swallows = covered(&po, c[accepted[a]].label, mark) > 0.5;
        for (int i = 0; i < x->n_claim; i++) mark[x->claim[i]] = 0;
        if (swallows) continue;
        x->accepted = true;
        accepted[na++] = order[q];
        for (int i = 0; i < x->n_claim; i++) owner[x->claim[i]] = x->label;
    }
    mem_free(owner); mem_free(order);

    /* a claim that lies mostly on one other (not accepted) cell becomes exactly that cell */
    i32 *count = NEW(i32, (size_t)po.top + 2);
    if (m->snap) for (int a = 0; a < na; a++) {
        Cell *x = &c[accepted[a]];
        i32 obj = 0;
        for (int i = 0; i < x->n_claim; i++) { i32 u = cells[x->claim[i]]; if (u > 0 && u != x->label) count[u]++; }
        for (int i = 0; i < x->n_claim; i++) { i32 u = cells[x->claim[i]]; if (u > 0 && u != x->label && (!obj || count[u] > count[obj] || (count[u] == count[obj] && u < obj))) obj = u; }
        int on_obj = obj ? count[obj] : 0;
        for (int i = 0; i < x->n_claim; i++) { i32 u = cells[x->claim[i]]; if (u > 0) count[u] = 0; }
        if (!obj || (double)on_obj / x->n_claim < SNAP_FRAC || c[of_label[obj] - 1].accepted) continue;
        int size = po.start[obj + 1] - po.start[obj], k = 0;
        i32 *claim = NEW(i32, x->n_claim + size);
        for (int i = 0; i < x->n_claim; i++) if (cells[x->claim[i]] != x->label && cells[x->claim[i]] != obj) claim[k++] = x->claim[i];
        for (i32 i = po.start[obj]; i < po.start[obj + 1]; i++) claim[k++] = po.pix[i];
        qsort(claim, (size_t)k, sizeof(i32), by_i32);
        x->snapped = k != x->n_claim;
        mem_free(x->claim);
        x->claim = claim; x->n_claim = k;
    }

    /* masks: buds get the label of their mother; cells that lie mostly inside a bud go with it */
    r.cell_masks = NEW_RAW(i32, n);
    memcpy(r.cell_masks, cells, n * sizeof(i32));
    u8 *is_bud = NEW(u8, n), *absorbed = NEW(u8, (size_t)po.top + 2);
    for (int a = 0; a < na; a++) {
        Cell *x = &c[accepted[a]];
        i32 *touched = NEW(i32, x->n_claim + 1), *flat = r.cell_masks;
        int nt = 0;
        for (int i = 0; i < x->n_claim; i++) mark[x->claim[i]] = 1;
        for (int i = 0; i < x->n_claim; i++) {
            i32 l = flat[x->claim[i]];
            if (l > 0 && l != x->label && !absorbed[l]) { absorbed[l] = covered(&po, l, mark) > 0.5 ? 1 : 2; touched[nt++] = l; }
        }
        for (int i = 0; i < x->n_claim; i++) { i32 l = flat[x->claim[i]]; mark[x->claim[i]] = l == 0 || l == x->label || absorbed[l] == 1 ? 2 : 0; }
        for (int t = 0; t < nt; t++) if (absorbed[touched[t]] == 1)
            for (i32 i = po.start[touched[t]]; i < po.start[touched[t] + 1]; i++) { flat[po.pix[i]] = x->label; is_bud[po.pix[i]] = 1; }
        for (int i = 0; i < x->n_claim; i++) if (mark[x->claim[i]]) { mark[x->claim[i]] = 0; flat[x->claim[i]] = x->label; is_bud[x->claim[i]] = 1; }
        for (int t = 0; t < nt; t++) absorbed[touched[t]] = 0;
        mem_free(touched);
    }
    r.bud_masks = NEW_RAW(u8, n);
    for (size_t i = 0; i < n; i++) r.bud_masks[i] = is_bud[i] ? BUD : r.cell_masks[i] > 0 ? MOTHER : BACKGROUND;
    mem_free(is_bud); mem_free(absorbed);

    /* flags: what a person should look at */
    int (*box)[4] = mem_raw(sizeof(int[4]) * ((size_t)po.top + 2));
    for (i32 l = 0; l <= po.top; l++) { box[l][0] = h; box[l][1] = w; box[l][2] = 0; box[l][3] = 0; }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = cells[(size_t)y * (size_t)w + (size_t)x];
        if (l <= 0) continue;
        if (y < box[l][0]) box[l][0] = y;
        if (x < box[l][1]) box[l][1] = x;
        if (y >= box[l][2]) box[l][2] = y + 1;
        if (x >= box[l][3]) box[l][3] = x + 1;
    }
    u8 *in_a_bud = NEW(u8, (size_t)po.top + 2);
    for (int a = 0; a < na; a++) {
        Cell *x = &c[accepted[a]];
        for (int i = 0; i < x->n_claim; i++) mark[x->claim[i]] = 1;
        for (int i = 0; i < x->n_claim; i++) {
            i32 l = cells[x->claim[i]];
            if (l > 0 && l != x->label && !in_a_bud[l] && covered(&po, l, mark) > 0.5) in_a_bud[l] = 1;
        }
        for (int i = 0; i < x->n_claim; i++) mark[x->claim[i]] = 0;
    }
    int cap = 0;
    char reason[96];
    for (int i = 0; i < nc; i++) {
        Cell *x = &c[i];
        const int *b = box[x->label];
        bool at_edge = b[0] == 0 || b[1] == 0 || b[2] >= h || b[3] >= w;
        if (x->accepted && x->margin < CLOSE_CALL)
            add_flag(&r, &cap, x->label, "close call", "two cells claim this bud almost equally strongly - check the mother", b);
        else if (x->accepted && x->strength < m->cut_off + BORDERLINE) {
            snprintf(reason, sizeof reason, "bud accepted, but only just (strength %.2f)", x->strength);
            add_flag(&r, &cap, x->label, "weak pair", reason, b);
        } else if (!x->accepted && x->n_claim && m->cut_off - BORDERLINE <= x->strength && x->strength < m->cut_off) {
            snprintf(reason, sizeof reason, "bud just below the cut-off (strength %.2f)", x->strength);
            add_flag(&r, &cap, x->label, "possible missed bud", reason, b);
        }
        if ((double)x->p[2] >= UNCLAIMED_BUD_P && !x->accepted && !in_a_bud[x->label] && !at_edge) {
            snprintf(reason, sizeof reason, "looks like a bud (P = %.2f) but no mother claimed it", (double)x->p[2]);
            add_flag(&r, &cap, x->label, "bud without mother", reason, b);
        }
    }
    mem_free(in_a_bud); mem_free(box);
    if (left_out) {
        u8 *has_bud = NEW(u8, (size_t)po.top + 2);
        for (int a = 0; a < na; a++) has_bud[c[accepted[a]].label] = 1;
        flag_left_out(m, image, left_out, cells, has_bud, &r, &cap);
        mem_free(has_bud);
    }
    mem_free(dic); mem_free(dapi); mem_free(ash);

    r.pairs = NEW(BudPair, na + 1);
    r.n_pairs = na;
    for (int a = 0; a < na; a++) {
        Cell *x = &c[accepted[a]];
        int px = 0;
        for (int i = 0; i < x->n_claim; i++) px += r.bud_masks[x->claim[i]] == BUD;
        char text[40];
        snprintf(text, sizeof text, "%.3f", x->strength);                           /* round(strength, 3) */
        r.pairs[a] = (BudPair){x->label, px, strtod(text, NULL), x->margin < CLOSE_CALL, x->snapped};
    }
    r.cells = NEW(BudCell, nc + 1);
    r.n_cells = nc;
    for (int i = 0; i < nc; i++) {
        r.cells[i] = (BudCell){c[i].label, (double)c[i].p[0], (double)c[i].p[1], (double)c[i].p[2], c[i].strength};
        mem_free(c[i].pixels); mem_free(c[i].prob); mem_free(c[i].claim);
    }
    mem_free(c); mem_free(accepted); mem_free(of_label); mem_free(count); mem_free(mark); mem_free(po.start); mem_free(po.pix);
    return r;
}

void buds_free(BudResult *r)
{
    mem_free(r->cell_masks); mem_free(r->bud_masks); mem_free(r->cells); mem_free(r->pairs); mem_free(r->flags);
    memset(r, 0, sizeof *r);
}

void buds_write_csv(const BudResult *r, const char *flags_file, const char *pairs_file, const char *cells_file)
{
    char a[40], b[40], c[40], d[40];
    Buf f = {0};
    if (flags_file) {
        buf_str(&f, "label,flag,reason,y0,x0,y1,x1\n");
        for (int i = 0; i < r->n_flags; i++) {
            const BudFlag *x = &r->flags[i];
            buf_fmt(&f, "%d", x->label);
            csv_field(&f, x->flag, false);
            csv_field(&f, x->reason, false);
            buf_fmt(&f, ",%d,%d,%d,%d\n", x->y0, x->x0, x->y1, x->x1);
        }
        file_write(flags_file, f.v, f.n);
        f.n = 0;
    }
    if (pairs_file) {
        buf_str(&f, "mother_label,bud_px,strength,close_call,snapped\n");
        for (int i = 0; i < r->n_pairs; i++) {
            const BudPair *x = &r->pairs[i];
            buf_fmt(&f, "%d,%d,%s,%s,%s\n", x->mother, x->bud_px, py_repr(x->strength, a), x->close_call ? "True" : "False", x->snapped ? "True" : "False");
        }
        file_write(pairs_file, f.v, f.n);
        f.n = 0;
    }
    if (cells_file) {
        buf_str(&f, r->n_cells ? "label,p_unbudded,p_budded,p_bud,strength\n" : "\"\"\n");
        for (int i = 0; i < r->n_cells; i++) {
            const BudCell *x = &r->cells[i];
            buf_fmt(&f, "%d,%s,%s,%s,%s\n", x->label, py_repr(x->p_unbudded, a), py_repr(x->p_budded, b), py_repr(x->p_bud, c), py_repr(x->strength, d));
        }
        file_write(cells_file, f.v, f.n);
    }
    mem_free(f.v);
}

/* ---- by hand ------------------------------------------------------------------------------------------ */
/* the cells that lie for more than half inside the pixels pix[0..k), the one with most pixels inside first */
static int cells_inside(const i32 *cells, const i32 *area, const i32 *pix, int k, i32 *count, i32 **found)
{
    int nf = 0, cap = 0;
    i32 *v = NULL;
    for (int i = 0; i < k; i++) { i32 l = cells[pix[i]]; if (l > 0) count[l]++; }
    for (int i = 0; i < k; i++) {
        i32 l = cells[pix[i]];
        if (l <= 0 || count[l] <= 0) continue;
        if ((double)count[l] / area[l] > 0.5) {
            if (nf == cap) { int c2 = cap ? cap * 2 : 8; v = mem_grow(v, sizeof(i32) * (size_t)cap, sizeof(i32) * (size_t)c2); cap = c2; }
            int at = nf++;
            while (at > 0 && (count[v[at - 1]] < count[l] || (count[v[at - 1]] == count[l] && v[at - 1] > l))) { v[at] = v[at - 1]; at--; }
            v[at] = l;
            count[l] = -count[l];                /* listed */
        } else count[l] = 0;
    }
    for (int i = 0; i < nf; i++) count[v[i]] = 0;
    *found = v;
    return nf;
}

BudAssignment assign_buds_to_mothers(const i32 *cells, const u8 *bud_masks, int h, int w)
{
    size_t n = (size_t)h * (size_t)w;
    BudAssignment a = {NEW(i32, n), NEW_RAW(i32, n), NULL, 0};
    i32 *v = NEW_RAW(i32, n);
    for (size_t i = 0; i < n; i++) v[i] = bud_masks[i] == BUD ? cells[i] + 1 : 0;
    a.n = label_parts(v, 1, h, w, false, a.bud_cc);
    mem_free(v);
    a.links = NEW(BudLink, a.n + 1);
    i32 top = max_label(cells, n);
    i32 *area = NEW(i32, (size_t)top + 2), *not_bud = NEW(i32, (size_t)top + 2), *count = NEW(i32, (size_t)top + 2);
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) { area[cells[i]]++; if (bud_masks[i] != BUD) not_bud[cells[i]]++; }
    PixelsOf comp = pixels_of(a.bud_cc, n), cell = pixels_of(cells, n);
    u8 *region = NEW(u8, n), *is_own = NEW(u8, (size_t)top + 2);
    i32 *rp = NEW_RAW(i32, n ? n : 1);
    for (int k = 1; k <= a.n; k++) {
        const i32 *pix = comp.pix + comp.start[k];
        int size = comp.start[k + 1] - comp.start[k];
        i32 dominant = cells[pix[0]];            /* all pixels of an area lie on the same cell (or on none) */
        if (dominant > 0 && not_bud[dominant] > size / 2) {
            a.links[k - 1] = (BudLink){dominant, dominant};
            for (int i = 0; i < size; i++) a.bud_labeled[pix[i]] = dominant;
            continue;
        }
        i32 *own;
        int n_own = cells_inside(cells, area, pix, size, count, &own);
        i32 own_label = n_own ? own[0] : 0;
        /* the area itself, or the whole cells it covers; then the cells that touch it */
        int nr = 0;
        if (n_own) for (int j = 0; j < n_own; j++) { is_own[own[j]] = 1; for (i32 i = cell.start[own[j]]; i < cell.start[own[j] + 1]; i++) rp[nr++] = cell.pix[i]; }
        else for (int i = 0; i < size; i++) rp[nr++] = pix[i];
        for (int i = 0; i < nr; i++) region[rp[i]] = 1;
        i32 mother = 0;
        static const int dy[4] = {-1, 1, 0, 0}, dx[4] = {0, 0, -1, 1};
        for (int pass = 0; pass < 3; pass++)         /* 0: mark the ring and count, 1: pick the mother, 2: clean up */
            for (int i = 0; i < nr; i++) {
                int y = rp[i] / w, x = rp[i] % w;
                for (int d = 0; d < 4; d++) {
                    int yy = y + dy[d], xx = x + dx[d];
                    if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
                    size_t o = (size_t)yy * (size_t)w + (size_t)xx;
                    i32 l = cells[o];
                    if (pass == 0) { if (!region[o]) { region[o] = 2; if (l > 0 && !is_own[l]) count[l]++; } }
                    else if (pass == 1) { if (region[o] == 2 && l > 0 && !is_own[l] && (!mother || count[l] > count[mother] || (count[l] == count[mother] && l < mother))) mother = l; }
                    else if (region[o] == 2) { region[o] = 0; if (l > 0) count[l] = 0; }
                }
            }
        for (int i = 0; i < nr; i++) region[rp[i]] = 0;
        int region_size = nr;
        for (int j = 0; j < n_own; j++) is_own[own[j]] = 0;
        if (!mother || (n_own && region_size > area[mother])) a.links[k - 1] = (BudLink){0, own_label};
        else {
            a.links[k - 1] = (BudLink){mother, own_label};
            for (int i = 0; i < size; i++) a.bud_labeled[pix[i]] = mother;
        }
        mem_free(own);
    }
    mem_free(area); mem_free(not_bud); mem_free(count); mem_free(region); mem_free(is_own); mem_free(rp);
    mem_free(comp.start); mem_free(comp.pix); mem_free(cell.start); mem_free(cell.pix);
    return a;
}

i32 *merge_buds_into_mothers(const i32 *cells, const BudAssignment *a, int h, int w)
{
    size_t n = (size_t)h * (size_t)w;
    i32 *out = NEW_RAW(i32, n);
    memcpy(out, cells, n * sizeof(i32));
    i32 top = max_label(cells, n);
    i32 *area = NEW(i32, (size_t)top + 2), *count = NEW(i32, (size_t)top + 2);
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) area[cells[i]]++;
    PixelsOf comp = pixels_of(a->bud_cc, n), cell = pixels_of(cells, n);
    for (int k = 1; k <= a->n; k++) {
        i32 mother = a->links[k - 1].mother;
        if (!mother) continue;
        const i32 *pix = comp.pix + comp.start[k];
        int size = comp.start[k + 1] - comp.start[k];
        i32 *in;
        int ni = cells_inside(cells, area, pix, size, count, &in);
        for (int j = 0; j < ni; j++) if (in[j] != mother) for (i32 i = cell.start[in[j]]; i < cell.start[in[j] + 1]; i++) out[cell.pix[i]] = mother;
        for (int i = 0; i < size; i++) if (cells[pix[i]] == 0) out[pix[i]] = mother;
        mem_free(in);
    }
    mem_free(area); mem_free(count); mem_free(comp.start); mem_free(comp.pix); mem_free(cell.start); mem_free(cell.pix);
    return out;
}

void bud_assignment_free(BudAssignment *a)
{
    mem_free(a->bud_labeled); mem_free(a->bud_cc); mem_free(a->links);
    memset(a, 0, sizeof *a);
}

void build_bud_seed(const i32 *cells, int h, int w, double bud_area_fraction, const u8 *keep_bud_mask, u8 *seed)
{
    size_t n = (size_t)h * (size_t)w;
    i32 top = max_label(cells, n);
    double *area = NEW(double, (size_t)top + 2), *sorted = NEW(double, (size_t)top + 2);
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) area[cells[i]]++;
    size_t k = 0;
    for (i32 l = 1; l <= top; l++) if (area[l] > 0) sorted[k++] = area[l];
    double threshold = bud_area_fraction * (k ? median_f64(sorted, k) : 0);
    for (size_t i = 0; i < n; i++)
        seed[i] = (keep_bud_mask && keep_bud_mask[i] == BUD) || (cells[i] > 0 && area[cells[i]] < threshold) ? BUD : cells[i] > 0 ? MOTHER : BACKGROUND;
    mem_free(area); mem_free(sorted);
}
