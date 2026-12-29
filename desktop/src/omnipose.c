/* omnipose.c - see omnipose.h. Arithmetic is done in single precision where Omnipose does, so that the same pixels come out. */
#include "omnipose.h"
#include "imgproc.h"
#include <math.h>
#include <stdlib.h>

#define DIAM_MEAN 30.0

OmniSettings omni_cells(void) { return (OmniSettings){.diameter = 50, .mask_threshold = -3, .flow_threshold = 1, .min_size = 10}; }
OmniSettings omni_nuclei(void) { return (OmniSettings){.diameter = 0, .mask_threshold = 0, .flow_threshold = 0, .min_size = 10}; }
double omni_scale(const OmniSettings *s) { return s->rescale > 0 ? s->rescale : s->diameter > 0 ? DIAM_MEAN / s->diameter : 1.0; }

/* ---- the network ---------------------------------------------------------------------------------- */
/* (v - q0.01%) / (q99.99% - q0.01%), clipped to 0..1 */
static void normalize99(float *v, size_t n)
{
    double lo = quantile_f32(v, n, 0.0001), hi = quantile_f32(v, n, 0.9999), den = hi - lo;
    float lof = (float)lo, denf = (float)den;
    for (size_t i = 0; i < n; i++) {
        float r = den > 0 && isfinite(den) ? (v[i] - lof) / denf : 0;
        v[i] = r < 0 ? 0 : r > 1 ? 1 : r;
    }
}

static int mirror(int i, int n)
{
    if (n == 1) return 0;
    int p = 2 * (n - 1);
    i %= p;
    if (i < 0) i += p;
    return i < n ? i : p - i;
}

typedef struct { int y0, x0; } Tile;

/* padded: ph x pw x 2 -> out: ph x pw x c, the network on overlapping tiles, blended */
static float *run_tiled(Net *net, const float *padded, int ph, int pw, int *channels)
{
    const int bsize = 224;
    const double overlap = 0.1;
    int th = MIN(bsize, ph), tw = MIN(bsize, pw);
    int ny = ph <= bsize ? 1 : (int)ceil((1 + 2 * overlap) * ph / bsize), nx = pw <= bsize ? 1 : (int)ceil((1 + 2 * overlap) * pw / bsize);
    int nt = ny * nx;
    Tile *tiles = NEW(Tile, nt);
    for (int j = 0; j < ny; j++) for (int i = 0; i < nx; i++) {
        tiles[j * nx + i].y0 = ny > 1 ? (j == ny - 1 ? ph - th : (int)(j * ((double)(ph - th) / (ny - 1)))) : 0;
        tiles[j * nx + i].x0 = nx > 1 ? (i == nx - 1 ? pw - tw : (int)(i * ((double)(pw - tw) / (nx - 1)))) : 0;
    }
    /* taper: 1 in the middle of a tile, falling to 0 at its edges */
    int big = MAX(th, tw);
    double *t1 = NEW(double, big), *wy = NEW(double, th), *wx = NEW(double, tw);
    for (int i = 0; i < big; i++) t1[i] = 1 / (1 + exp((fabs(i - (big - 1) / 2.0) - (big / 2.0 - 20)) / 7.5));
    for (int i = 0; i < th; i++) wy[i] = t1[big / 2 - th / 2 + i];
    for (int i = 0; i < tw; i++) wx[i] = t1[big / 2 - tw / 2 + i];

    size_t tn = (size_t)th * (size_t)tw;
    float *sum = NULL, *weight = NEW(float, (size_t)ph * (size_t)pw);
    float *in = NEW_RAW(float, 8 * tn * 2);
    int c = 0;
    for (int first = 0; first < nt; first += 8) {
        check_cancel();
        int count = MIN(8, nt - first);
        for (int k = 0; k < count; k++) {
            Tile t = tiles[first + k];
            float *d = in + (size_t)k * tn * 2;
            for (int y = 0; y < th; y++) memcpy(d + (size_t)y * (size_t)tw * 2, padded + ((size_t)(t.y0 + y) * (size_t)pw + (size_t)t.x0) * 2, (size_t)tw * 2 * sizeof(float));
            /* every tile is normalised on its own, over both channels together */
            double lo = quantile_f32(d, tn * 2, 0.0001), hi = quantile_f32(d, tn * 2, 0.9999), den = hi - lo;
            for (size_t i = 0; i < tn * 2; i++) {
                double r = den > 0 && isfinite(den) ? ((double)d[i] - lo) / den : 0;
                d[i] = (float)(r < 0 ? 0 : r > 1 ? 1 : r);
            }
        }
        Map out[4];
        nn_run(net, in, count, th, tw, out);
        c = out[0].c;
        if (!sum) sum = NEW(float, (size_t)ph * (size_t)pw * (size_t)c);
        for (int k = 0; k < count; k++) {
            Tile t = tiles[first + k];
            const float *o = out[0].v + (size_t)k * tn * (size_t)c;
            for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {
                double m = wy[y] * wx[x];
                size_t at = (size_t)(t.y0 + y) * (size_t)pw + (size_t)(t.x0 + x);
                for (int q = 0; q < c; q++) sum[at * (size_t)c + (size_t)q] = (float)((double)sum[at * (size_t)c + (size_t)q] + (double)o[((size_t)y * (size_t)tw + (size_t)x) * (size_t)c + (size_t)q] * m);
                weight[at] = (float)((double)weight[at] + m);
            }
        }
        for (int i = 0; i < net->n_out; i++) mem_free(out[i].v);
    }
    for (size_t i = 0; i < (size_t)ph * (size_t)pw; i++) for (int q = 0; q < c; q++) sum[i * (size_t)c + (size_t)q] /= weight[i];
    mem_free(tiles); mem_free(t1); mem_free(wy); mem_free(wx); mem_free(weight); mem_free(in);
    *channels = c;
    return sum;
}

Flows omnipose_flows(Net *net, const float *first, const float *second, int h, int w, const OmniSettings *s)
{
    const float *src[2] = {first, second};
    size_t n = (size_t)h * (size_t)w;
    double scale = omni_scale(s);
    int sh = h, sw = w;
    if (scale != 1.0) { sh = (int)round_even(h * scale); sw = (int)round_even(w * scale); }
    if (sh < 1 || sw < 1) fail("the image is too small for Omnipose at this diameter");
    float *chan[2] = {NULL, NULL};
    for (int k = 0; k < 2; k++) {
        if (!src[k]) continue;
        float *v = NEW_RAW(float, n);
        memcpy(v, src[k], n * sizeof(float));
        if (quantile_f32(v, n, 0.99) > quantile_f32(v, n, 0.01) + 0.001) normalize99(v, n);
        if (scale != 1.0) { chan[k] = zoom_f32(v, h, w, sh, sw, 3); mem_free(v); }
        else chan[k] = v;
    }
    /* mirrored border: up to a multiple of 16, plus 8 px on every side */
    int ly = (16 - sh % 16) % 16, lx = (16 - sw % 16) % 16;
    int py = 8 + ly / 2, px = 8 + lx / 2, ph = sh + 16 + ly, pw = sw + 16 + lx;
    float *padded = NEW(float, (size_t)ph * (size_t)pw * 2);
    for (int k = 0; k < 2; k++) if (chan[k])
        for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++)
            padded[((size_t)y * (size_t)pw + (size_t)x) * 2 + (size_t)k] = chan[k][(size_t)mirror(y - py, sh) * (size_t)sw + (size_t)mirror(x - px, sw)];
    mem_free(chan[0]); mem_free(chan[1]);

    float *net_out;
    int c;
    if (s->tile) net_out = run_tiled(net, padded, ph, pw, &c);
    else {
        Map out[4];
        nn_run(net, padded, 1, ph, pw, out);
        net_out = out[0].v; c = out[0].c;
        for (int i = 1; i < net->n_out; i++) mem_free(out[i].v);
    }
    mem_free(padded);

    Flows f = {NEW_RAW(float, n * (size_t)c), h, w, c};
    float *plane = NEW_RAW(float, (size_t)sh * (size_t)sw);
    for (int q = 0; q < c; q++) {
        for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++)
            plane[(size_t)y * (size_t)sw + (size_t)x] = net_out[((size_t)(y + py) * (size_t)pw + (size_t)(x + px)) * (size_t)c + (size_t)q];
        if (scale != 1.0) {
            float *z = zoom_f32(plane, sh, sw, h, w, 1);
            for (size_t i = 0; i < n; i++) f.v[i * (size_t)c + (size_t)q] = z[i];
            mem_free(z);
        } else
            for (size_t i = 0; i < n; i++) f.v[i * (size_t)c + (size_t)q] = plane[i];
    }
    mem_free(plane); mem_free(net_out);
    return f;
}

/* ---- following the flow --------------------------------------------------------------------------- */
typedef struct { const float *fy, *fx; int h, w, niter; const i32 *pix; float *py, *px; int n; } StepJob;
#define STEP_CHUNK 4096
static void step_chunk(void *ctx, int chunk)
{
    StepJob *j = ctx;
    int w = j->w, h = j->h;
    float sy = (float)(h - 1), sx = (float)(w - 1);
    int end = MIN(j->n, (chunk + 1) * STEP_CHUNK);
    for (int i = chunk * STEP_CHUNK; i < end; i++) {
        float y = 2 * (float)(j->pix[i] / w) / sy - 1, x = 2 * (float)(j->pix[i] % w) / sx - 1;
        float oy = 0, ox = 0;
        for (int t = -1; t < j->niter; t++) {
            int iy = (int)nearbyintf((y + 1) / 2 * sy), ix = (int)nearbyintf((x + 1) / 2 * sx);
            float vy = 0, vx = 0;
            if (iy >= 0 && iy < h && ix >= 0 && ix < w) { vy = j->fy[(size_t)iy * (size_t)w + (size_t)ix]; vx = j->fx[(size_t)iy * (size_t)w + (size_t)ix]; }
            if (t < 0) { oy = vy; ox = vx; continue; }
            vy = (vy + oy) / 2; vx = (vx + ox) / 2;
            oy = vy; ox = vx;
            vy /= (float)(1 + t); vx /= (float)(1 + t);
            y += vy; x += vx;
            y = y < -1 ? -1 : y > 1 ? 1 : y;
            x = x < -1 ? -1 : x > 1 ? 1 : x;
        }
        j->py[i] = (y + 1) * 0.5f * sy;
        j->px[i] = (x + 1) * 0.5f * sx;
    }
}

/* ---- clustering of the end points (DBSCAN, eps = sqrt 2, 5 points) ------------------------------------ */
static i32 root_of(i32 *up, i32 i)
{
    while (up[i] != i) { up[i] = up[up[i]]; i = up[i]; }
    return i;
}

/* label[i] = cluster 0.. or -1 */
static void cluster_points(const float *py, const float *px, int n, int h, int w, i32 *label)
{
    const double eps = sqrt(2.0), eps2 = eps * eps;
    const int need = 5;
    size_t cells = (size_t)h * (size_t)w;
    i32 *start = NEW(i32, cells + 1), *order = NEW_RAW(i32, n + 1), *cell = NEW_RAW(i32, n + 1);
    for (int i = 0; i < n; i++) {
        int cy = CLAMP((int)floorf(py[i]), 0, h - 1), cx = CLAMP((int)floorf(px[i]), 0, w - 1);
        cell[i] = cy * w + cx;
        start[cell[i] + 1]++;
    }
    for (size_t c = 0; c < cells; c++) start[c + 1] += start[c];
    i32 *fill = NEW_RAW(i32, cells + 1);
    memcpy(fill, start, cells * sizeof(i32));
    for (int i = 0; i < n; i++) order[fill[cell[i]]++] = i;
    mem_free(fill);
#define D2(a, b) (((double)py[a] - py[b]) * ((double)py[a] - py[b]) + ((double)px[a] - px[b]) * ((double)px[a] - px[b]))
    /* core points: at least 5 points (itself included) within eps. Points of one cell are always within eps of each other. */
    u8 *core = NEW(u8, n + 1), *has_core = NEW(u8, cells);
    for (int i = 0; i < n; i++) {
        int c = cell[i], count = start[c + 1] - start[c];
        if (count < need) {
            int cy = c / w, cx = c % w;
            for (int dy = -2; dy <= 2 && count < need; dy++) for (int dx = -2; dx <= 2 && count < need; dx++) {
                int yy = cy + dy, xx = cx + dx;
                if ((!dy && !dx) || yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
                int o = yy * w + xx;
                for (i32 k = start[o]; k < start[o + 1] && count < need; k++) if (D2(i, order[k]) <= eps2) count++;
            }
        }
        if (count >= need) { core[i] = 1; has_core[c] = 1; }
    }
    /* the core points of a cell belong together; join cells that have a pair of core points within eps */
    i32 *up = NEW_RAW(i32, cells + 1);
    for (size_t c = 0; c < cells; c++) up[c] = (i32)c;
    for (int pass = 1; pass <= 2; pass++)
        for (int cy = 0; cy < h; cy++) for (int cx = 0; cx < w; cx++) {
            int a = cy * w + cx;
            if (!has_core[a]) continue;
            for (int dy = 0; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
                if (dy == 0 && dx <= 0) continue;
                if ((MAX(abs(dy), abs(dx)) == 1) != (pass == 1)) continue;
                int yy = cy + dy, xx = cx + dx;
                if (yy >= h || xx < 0 || xx >= w) continue;
                int b = yy * w + xx;
                if (!has_core[b]) continue;
                i32 ra = root_of(up, a), rb = root_of(up, b);
                if (ra == rb) continue;
                bool link = false;
                for (i32 p = start[a]; p < start[a + 1] && !link; p++) if (core[order[p]])
                    for (i32 q = start[b]; q < start[b + 1]; q++) if (core[order[q]] && D2(order[p], order[q]) <= eps2) { link = true; break; }
                if (link) { if (ra < rb) up[rb] = ra; else up[ra] = rb; }
            }
        }
    /* number the clusters in the order of their first point */
    i32 *number = NEW_RAW(i32, cells + 1);
    for (size_t c = 0; c < cells; c++) number[c] = -1;
    i32 count = 0;
    for (int i = 0; i < n; i++) {
        label[i] = -1;
        if (!core[i]) continue;
        i32 r = root_of(up, cell[i]);
        if (number[r] < 0) number[r] = count++;
        label[i] = number[r];
    }
    /* other points join the cluster of the nearest core point within eps */
    for (int i = 0; i < n; i++) {
        if (core[i]) continue;
        int cy = cell[i] / w, cx = cell[i] % w;
        double best = INFINITY;
        for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
            int yy = cy + dy, xx = cx + dx;
            if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
            int o = yy * w + xx;
            if (!has_core[o]) continue;
            for (i32 k = start[o]; k < start[o + 1]; k++) {
                int q = order[k];
                if (!core[q]) continue;
                double d = D2(i, q);
                if (d <= eps2 && d < best) { best = d; label[i] = number[root_of(up, cell[q])]; }
            }
        }
    }
    /* what is still left over: of its 5 nearest points, the nearest that has a cluster, when closer than eps */
    i32 *snap = NEW_RAW(i32, n + 1);
    for (int i = 0; i < n; i++) {
        snap[i] = label[i];
        if (label[i] >= 0) continue;
        int cy = cell[i] / w, cx = cell[i] % w, found = 0;
        double nd[5]; i32 nl[5], ni[5];
        for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
            int yy = cy + dy, xx = cx + dx;
            if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
            int o = yy * w + xx;
            for (i32 k = start[o]; k < start[o + 1]; k++) {
                int q = order[k];
                double d = q == i ? 0 : sqrt(D2(i, q));
                if (!(d < eps)) continue;
                int at = found;
                while (at > 0 && (nd[at - 1] > d || (nd[at - 1] == d && ni[at - 1] > q))) at--;
                if (at >= 5) continue;
                for (int m = MIN(found, 4); m > at; m--) { nd[m] = nd[m - 1]; nl[m] = nl[m - 1]; ni[m] = ni[m - 1]; }
                nd[at] = d; nl[at] = label[q]; ni[at] = q;
                if (found < 5) found++;
            }
        }
        for (int m = 0; m < found; m++) if (nl[m] >= 0) { snap[i] = nl[m]; break; }
    }
    memcpy(label, snap, (size_t)n * sizeof(i32));
#undef D2
    mem_free(snap); mem_free(number); mem_free(up); mem_free(core); mem_free(has_core); mem_free(start); mem_free(order); mem_free(cell);
}

/* ---- do the objects agree with their flow? ---------------------------------------------------------- */
/* The flow field that the objects themselves would give (a smooth distance field per object and its slope) is compared with
   the flow of the network; objects whose mean squared difference is above the threshold are removed. */
static float eikonal(float a, float b, float fsq)
{
    float sum = a + b, sum2 = a * a + b * b;
    float x = sum * sum - 2 * (sum2 - fsq);
    return 0.5f * (sum + sqrtf(x < 0 ? 0 : x));
}

static void remove_bad_flow(i32 *lab, const float *flows, int c, int h, int w, double threshold)
{
    size_t n = (size_t)h * (size_t)w;
    int count = renumber(lab, n);
    if (!count) return;
    int np = 0;
    i32 *index = NEW_RAW(i32, n);
    for (size_t i = 0; i < n; i++) index[i] = lab[i] ? np++ : -1;
    i32 (*nb)[9] = mem_raw(sizeof(i32[9]) * (size_t)np);          /* neighbour's number, -1 = not of this object */
    i32 *pix = NEW_RAW(i32, np);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        if (!lab[i]) continue;
        pix[index[i]] = (i32)i;
        for (int k = 0; k < 9; k++) {
            int yy = CLAMP(y + k / 3 - 1, 0, h - 1), xx = CLAMP(x + k % 3 - 1, 0, w - 1);
            size_t o = (size_t)yy * (size_t)w + (size_t)xx;
            nb[index[i]][k] = k != 4 && lab[o] == lab[i] ? index[o] : -1;
        }
    }
    float *dist = NEW_RAW(float, n);
    edt_labels(lab, h, w, dist);
    float dmax = 0;
    for (size_t i = 0; i < n; i++) if (dist[i] > dmax) dmax = dist[i];
    mem_free(dist);
    int n_iter = (int)ceil((double)dmax * 1.16) + 1;

    float *T = NEW_RAW(float, np), *T0 = NEW_RAW(float, np), *N = NEW_RAW(float, np);
    for (int i = 0; i < np; i++) T[i] = T0[i] = 1;
#define V(A, k) (nb[i][k] >= 0 ? A[nb[i][k]] : 0)
    for (int t = 0;; t++) {
        double err = 0;
        for (int i = 0; i < np; i++) {
            float u1 = eikonal(fminf(V(T, 1), V(T, 7)), fminf(V(T, 3), V(T, 5)), 1.0f);
            float u2 = eikonal(fminf(V(T, 0), V(T, 8)), fminf(V(T, 2), V(T, 6)), 2.0f);
            N[i] = sqrtf(u1 * u2);
            float d = N[i] - T0[i];
            err += (double)(d * d);
        }
        bool more = (float)(err / np) > 0.001f && t < n_iter;
        if (t < 1) {
            for (int i = 0; i < np; i++) {
                float sum = 0;
                for (int k = 0; k < 9; k++) sum += V(N, k);
                T[i] = sum / 9;
            }
        } else { float *sw = T; T = N; N = sw; }
        memcpy(T0, T, (size_t)np * sizeof(float));
        if (!more) break;
    }
    float *my = NEW_RAW(float, np), *mx = NEW_RAW(float, np);
    for (int i = 0; i < np; i++) {
        float a = V(T, 8) - V(T, 0), b = V(T, 6) - V(T, 2);
        float cy = 2 * (V(T, 7) - V(T, 1)) / 4, cx = 2 * (V(T, 5) - V(T, 3)) / 4;
        float oy = (2 * a + 2 * b) / 8, ox = (2 * a - 2 * b) / 8;
        my[i] = (cy + oy) / 2; mx[i] = (cx + ox) / 2;
    }
    double *ey = NEW(double, (size_t)count + 1), *ex = NEW(double, (size_t)count + 1), *size = NEW(double, (size_t)count + 1);
    for (int i = 0; i < np; i++) {
        float wsum = 0, sy = 0, sx = 0;
        for (int k = 0; k < 9; k++) {
            i32 q = nb[i][k];
            if (q < 0) continue;
            float wt = fabsf(my[q] * my[i] + mx[q] * mx[i]);
            wsum += wt; sy += my[q] * wt; sx += mx[q] * wt;
        }
        float gy = wsum != 0 ? sy / wsum : 0, gx = wsum != 0 ? sx / wsum : 0;
        const float *f = flows + (size_t)pix[i] * (size_t)c;
        float dy = gy - f[0] / 5, dx = gx - f[1] / 5;
        i32 l = lab[pix[i]];
        ey[l] += (double)(dy * dy); ex[l] += (double)(dx * dx); size[l]++;
    }
#undef V
    for (size_t i = 0; i < n; i++) if (lab[i] && ey[lab[i]] / size[lab[i]] + ex[lab[i]] / size[lab[i]] > threshold) lab[i] = 0;
    compact(lab, n);
    mem_free(ey); mem_free(ex); mem_free(size); mem_free(my); mem_free(mx); mem_free(T); mem_free(T0); mem_free(N);
    mem_free(nb); mem_free(pix); mem_free(index);
}

/* ---- small objects and holes ------------------------------------------------------------------------ */
static void fill_and_filter(i32 *lab, int h, int w, int min_size)
{
    size_t n = (size_t)h * (size_t)w;
    int count = renumber(lab, n);
    int (*box)[4] = mem_raw(sizeof(int[4]) * ((size_t)count + 1));
    for (int l = 0; l <= count; l++) { box[l][0] = h; box[l][1] = w; box[l][2] = -1; box[l][3] = -1; }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = lab[(size_t)y * (size_t)w + (size_t)x];
        if (!l) continue;
        if (y < box[l][0]) box[l][0] = y;
        if (x < box[l][1]) box[l][1] = x;
        if (y > box[l][2]) box[l][2] = y;
        if (x > box[l][3]) box[l][3] = x;
    }
    int next = 0;
    for (int l = 1; l <= count; l++) {
        int y0 = box[l][0], x0 = box[l][1], bh = box[l][2] - y0 + 1, bw = box[l][3] - x0 + 1;
        if (bh <= 0) continue;
        u8 *m = NEW(u8, (size_t)(bh + 2) * (size_t)(bw + 2));
        int size = 0;
        for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++)
            if (lab[(size_t)(y0 + y) * (size_t)w + (size_t)(x0 + x)] == l) { m[(size_t)(y + 1) * (size_t)(bw + 2) + (size_t)(x + 1)] = 1; size++; }
        if (min_size > 0 && size < min_size) {
            for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++)
                if (m[(size_t)(y + 1) * (size_t)(bw + 2) + (size_t)(x + 1)]) lab[(size_t)(y0 + y) * (size_t)w + (size_t)(x0 + x)] = 0;
        } else {
            remove_small_holes(m, bh + 2, bw + 2, size * 3 / 100.0);
            next++;
            for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++)
                if (m[(size_t)(y + 1) * (size_t)(bw + 2) + (size_t)(x + 1)]) lab[(size_t)(y0 + y) * (size_t)w + (size_t)(x0 + x)] = next;
        }
        mem_free(m);
    }
    mem_free(box);
}

/* ---- masks from the network output ------------------------------------------------------------------ */
i32 *omnipose_masks(const Flows *f, const OmniSettings *s)
{
    int h = f->h, w = f->w, c = f->c;
    size_t n = (size_t)h * (size_t)w;
    i32 *lab = NEW(i32, n);
    /* foreground: connected areas above threshold - 1 that reach above the threshold */
    float high = (float)s->mask_threshold, low = (float)(s->mask_threshold - 1);
    u8 *cell = NEW_RAW(u8, n);
    for (size_t i = 0; i < n; i++) cell[i] = f->v[i * (size_t)c + 2] > low;
    int parts = label_mask(cell, 1, h, w, false, lab);
    u8 *keep = NEW(u8, (size_t)parts + 1);
    for (size_t i = 0; i < n; i++) if (lab[i] && f->v[i * (size_t)c + 2] > high) keep[lab[i]] = 1;
    int np = 0;
    for (size_t i = 0; i < n; i++) { cell[i] = keep[lab[i]]; np += cell[i]; lab[i] = 0; }
    mem_free(keep);
    if (!np) { mem_free(cell); return lab; }

    /* direction of the flow, scaled by how strongly it converges */
    float *fy = NEW(float, n), *fx = NEW(float, n), *div = NEW_RAW(float, n);
    for (size_t i = 0; i < n; i++) {
        if (!cell[i]) continue;
        float y = f->v[i * (size_t)c], x = f->v[i * (size_t)c + 1], mag = sqrtf(y * y + x * x);
        if (mag > 0 && isfinite(mag)) { fy[i] = y / mag; fx[i] = x / mag; }
    }
    if (h < 2 || w < 2) memset(div, 0, n * sizeof(float));
    else for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        float gy = y == 0 ? fy[i + (size_t)w] - fy[i] : y == h - 1 ? fy[i] - fy[i - (size_t)w] : (fy[i + (size_t)w] - fy[i - (size_t)w]) / 2;
        float gx = x == 0 ? fx[i + 1] - fx[i] : x == w - 1 ? fx[i] - fx[i - 1] : (fx[i + 1] - fx[i - 1]) / 2;
        div[i] = gy + gx;
    }
    normalize99(div, n);
    float scale = (float)omni_scale(s);
    double dsum = 0, dcount = 0;
    for (size_t i = 0; i < n; i++) {
        fy[i] = fy[i] * div[i] / scale; fx[i] = fx[i] * div[i] / scale;
        float d = f->v[i * (size_t)c + 2];
        if (d > 0) { dsum += d; dcount++; }
    }
    mem_free(div);
    int niter = s->niter > 0 ? s->niter : dcount ? (int)(6 * (float)(dsum / dcount)) : 0;

    /* every foreground pixel walks along the flow; pixels that end up together are one object */
    i32 *pix = NEW_RAW(i32, np);
    np = 0;
    for (size_t i = 0; i < n; i++) if (cell[i]) pix[np++] = (i32)i;
    float sy = (float)(h - 1), sx = (float)(w - 1);
    for (size_t i = 0; i < n; i++) { fy[i] = 2 * fy[i] / sy; fx[i] = 2 * fx[i] / sx; }
    StepJob job = {fy, fx, h, w, niter, pix, NEW_RAW(float, np), NEW_RAW(float, np), np};
    parallel_for((np + STEP_CHUNK - 1) / STEP_CHUNK, step_chunk, &job);
    mem_free(fy); mem_free(fx);
    check_cancel();
    i32 *cl = NEW_RAW(i32, np);
    cluster_points(job.py, job.px, np, h, w, cl);
    for (int i = 0; i < np; i++) lab[pix[i]] = cl[i] + 1;
    mem_free(cl); mem_free(job.py); mem_free(job.px); mem_free(pix);
    check_cancel();

    if (s->flow_threshold > 0 && max_label(lab, n) > 0) remove_bad_flow(lab, f->v, c, h, w, s->flow_threshold);
    fill_and_filter(lab, h, w, s->min_size);
    for (size_t i = 0; i < n; i++) if (!cell[i]) lab[i] = 0;
    renumber(lab, n);
    mem_free(cell);
    return lab;
}

i32 *omnipose_run(Net *net, const float *first, const float *second, int h, int w, const OmniSettings *s)
{
    double tic = now();
    Flows f = omnipose_flows(net, first, second, h, w, s);
    double t_net = now() - tic;
    tic = now();
    i32 *lab = omnipose_masks(&f, s);
    log_line("....seconds: network %.1f, masks from the flows %.1f", t_net, now() - tic);
    mem_free(f.v);
    return lab;
}
