/* imgproc.c - labelling, object shapes, distances, resampling and filters. */
#include "imgproc.h"
#include <math.h>
#include <stdlib.h>

/* ---- numbers ------------------------------------------------------------------------------------ */
i64 round_even(double x)
{
    double f = floor(x), r = x - f;
    if (r > 0.5 || (r == 0.5 && fmod(f, 2) != 0)) f += 1;
    return (i64)f;
}

#define SELECT(T, NAME) \
static void NAME(T *v, size_t n, size_t k) \
{ \
    size_t lo = 0, hi = n - 1; \
    while (lo < hi) { \
        T p = v[lo + (hi - lo) / 2]; \
        size_t i = lo, j = hi; \
        for (;;) { \
            while (v[i] < p) i++; \
            while (p < v[j]) j--; \
            if (i >= j) break; \
            T t = v[i]; v[i] = v[j]; v[j] = t; \
            i++; j--; \
        } \
        /* v[lo..i-1] <= p, v[j+1..hi] >= p */ \
        if (k <= j) hi = j; else lo = j + 1; \
    } \
}
SELECT(float, sel_f32)
SELECT(double, sel_f64)
void select_f64(double *v, size_t n, size_t k) { if (n) sel_f64(v, n, k); }

/* a[lo] and a[lo+1] interpolated as NumPy does ("linear") */
static double lerp_q(double a, double b, double t)
{
    double d = b - a;
    return t >= 0.5 ? b - d * (1 - t) : a + d * t;
}

double quantile_f32(const float *v, size_t n, double q)
{
    if (!n) return NAN;
    float *c = NEW_RAW(float, n);
    memcpy(c, v, n * sizeof(float));
    double at = q * (double)(n - 1);
    size_t lo = (size_t)floor(at);
    if (lo >= n - 1) lo = n - 1;
    sel_f32(c, n, lo);
    double a = c[lo], b = a;
    if (lo + 1 < n) { b = c[lo + 1]; for (size_t i = lo + 2; i < n; i++) if (c[i] < b) b = c[i]; }
    mem_free(c);
    return lerp_q(a, b, at - (double)lo);
}

double quantile_f64(const double *v, size_t n, double q)
{
    if (!n) return NAN;
    double *c = NEW_RAW(double, n);
    memcpy(c, v, n * sizeof(double));
    double at = q * (double)(n - 1);
    size_t lo = (size_t)floor(at);
    if (lo >= n - 1) lo = n - 1;
    sel_f64(c, n, lo);
    double a = c[lo], b = a;
    if (lo + 1 < n) { b = c[lo + 1]; for (size_t i = lo + 2; i < n; i++) if (c[i] < b) b = c[i]; }
    mem_free(c);
    return lerp_q(a, b, at - (double)lo);
}

double quantile_u16(const u16 *v, size_t n, double q)
{
    if (!n) return NAN;
    size_t *count = NEW(size_t, 65537);
    for (size_t i = 0; i < n; i++) count[v[i]]++;
    double at = q * (double)(n - 1);
    size_t lo = (size_t)floor(at), sum = 0;
    if (lo >= n - 1) lo = n - 1;
    int a = 0;
    while ((sum += count[a]) <= lo) a++;
    int b = a;
    if (lo + 1 < n && sum <= lo + 1) do b++; while (!count[b]);
    mem_free(count);
    return lerp_q(a, b, at - (double)lo);
}

double median_f64(double *v, size_t n)
{
    if (!n) return NAN;
    sel_f64(v, n, n / 2);
    double b = v[n / 2];
    if (n & 1) return b;
    double a = v[0];
    for (size_t i = 1; i < n / 2; i++) if (v[i] > a) a = v[i];
    return (a + b) / 2;
}

/* ---- labels ------------------------------------------------------------------------------------- */
static i32 find_root(i32 *up, i32 i)
{
    while (up[i] != i) { up[i] = up[up[i]]; i = up[i]; }
    return i;
}

int label_parts(const i32 *v, int d, int h, int w, bool full, i32 *out)
{
    size_t n = (size_t)d * (size_t)h * (size_t)w;
    if (n >= 0x7fffffff) fail("image too large to label");
    i32 *up = NEW_RAW(i32, n ? n : 1);
    /* the neighbours that come earlier in reading order */
    int off[13][3], k = 0;
    for (int dz = -1; dz <= 0; dz++) for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        if (dz * 9 + dy * 3 + dx >= 0) continue;
        if (!full && abs(dz) + abs(dy) + abs(dx) != 1) continue;
        off[k][0] = dz; off[k][1] = dy; off[k][2] = dx; k++;
    }
    size_t i = 0;
    for (int z = 0; z < d; z++) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++, i++) {
        up[i] = (i32)i;
        if (!v[i]) continue;
        i32 root = (i32)i;
        for (int j = 0; j < k; j++) {
            int zz = z + off[j][0], yy = y + off[j][1], xx = x + off[j][2];
            if (zz < 0 || yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
            size_t o = ((size_t)zz * (size_t)h + (size_t)yy) * (size_t)w + (size_t)xx;
            if (v[o] != v[i]) continue;
            i32 r = find_root(up, (i32)o);
            if (r < root) { up[root] = r; root = r; } else if (r > root) up[r] = root;
        }
        up[i] = root;
    }
    int count = 0;
    for (i = 0; i < n; i++) {                  /* a root is the first pixel of its part, so numbers follow reading order */
        if (!v[i]) { out[i] = 0; continue; }
        i32 r = find_root(up, (i32)i);
        out[i] = r == (i32)i ? ++count : out[r];
    }
    mem_free(up);
    return count;
}

int label_mask(const u8 *mask, int d, int h, int w, bool full, i32 *out)
{
    size_t n = (size_t)d * (size_t)h * (size_t)w;
    i32 *v = NEW_RAW(i32, n ? n : 1);
    for (size_t i = 0; i < n; i++) v[i] = mask[i] != 0;
    int c = label_parts(v, d, h, w, full, out);
    mem_free(v);
    return c;
}

i32 max_label(const i32 *v, size_t n)
{
    i32 m = 0;
    for (size_t i = 0; i < n; i++) if (v[i] > m) m = v[i];
    return m;
}

int renumber(i32 *v, size_t n)
{
    i32 *map = NEW(i32, (size_t)max_label(v, n) + 1);
    int c = 0;
    for (size_t i = 0; i < n; i++) if (v[i] > 0) {
        if (!map[v[i]]) map[v[i]] = ++c;
        v[i] = map[v[i]];
    }
    mem_free(map);
    return c;
}

int compact(i32 *v, size_t n)
{
    i32 m = max_label(v, n), *map = NEW(i32, (size_t)m + 1);
    int c = 0;
    for (size_t i = 0; i < n; i++) if (v[i] > 0) map[v[i]] = 1;
    for (i32 j = 1; j <= m; j++) if (map[j]) map[j] = ++c;
    for (size_t i = 0; i < n; i++) if (v[i] > 0) v[i] = map[v[i]];
    mem_free(map);
    return c;
}

void clear_border(i32 *v, int h, int w)
{
    size_t n = (size_t)h * (size_t)w;
    i32 *lab = NEW_RAW(i32, n + 1);
    int c = label_parts(v, 1, h, w, true, lab);
    u8 *gone = NEW(u8, (size_t)c + 1);
    for (int x = 0; x < w; x++) { gone[lab[x]] = 1; gone[lab[(size_t)(h - 1) * (size_t)w + (size_t)x]] = 1; }
    for (int y = 0; y < h; y++) { gone[lab[(size_t)y * (size_t)w]] = 1; gone[lab[(size_t)y * (size_t)w + (size_t)w - 1]] = 1; }
    for (size_t i = 0; i < n; i++) if (gone[lab[i]]) v[i] = 0;
    mem_free(gone); mem_free(lab);
}

void expand_labels(const i32 *v, int h, int w, double distance, i32 *out)
{
    size_t n = (size_t)h * (size_t)w;
    u8 *bg = NEW_RAW(u8, n + 1);
    float *dist = NEW_RAW(float, n + 1);
    i32 *near = NEW_RAW(i32, n + 1);
    for (size_t i = 0; i < n; i++) bg[i] = v[i] == 0;
    edt(bg, h, w, dist, near);
    for (size_t i = 0; i < n; i++) out[i] = near[i] >= 0 && dist[i] <= distance ? v[near[i]] : 0;
    mem_free(bg); mem_free(dist); mem_free(near);
}

void remove_small_holes(u8 *mask, int h, int w, double max_area)
{
    size_t n = (size_t)h * (size_t)w;
    u8 *inv = NEW_RAW(u8, n + 1);
    i32 *lab = NEW_RAW(i32, n + 1);
    for (size_t i = 0; i < n; i++) inv[i] = !mask[i];
    int c = label_mask(inv, 1, h, w, false, lab);
    i32 *size = NEW(i32, (size_t)c + 1);
    for (size_t i = 0; i < n; i++) size[lab[i]]++;
    for (size_t i = 0; i < n; i++) if (lab[i] && size[lab[i]] < max_area) mask[i] = 1;
    mem_free(size); mem_free(lab); mem_free(inv);
}

/* ---- shape of labelled objects ------------------------------------------------------------------ */
static double perimeter_of(const u8 *m, int h, int w)          /* m has a 1-pixel empty rim, h and w include it */
{
    static const int kernel[3][3] = {{10, 2, 10}, {2, 1, 2}, {10, 2, 10}};
    u8 *edge = NEW(u8, (size_t)h * (size_t)w);
#define M(y, x) m[(size_t)(y) * (size_t)w + (size_t)(x)]
#define B(y, x) edge[(size_t)(y) * (size_t)w + (size_t)(x)]
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++)
        B(y, x) = M(y, x) && !(M(y - 1, x) && M(y + 1, x) && M(y, x - 1) && M(y, x + 1));
    double count[50] = {0};
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) {
        int s = 0;
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) s += kernel[j + 1][i + 1] * B(y + j, x + i);
        if (s < 50) count[s]++;
    }
#undef M
#undef B
    mem_free(edge);
    return count[5] + count[7] + count[15] + count[17] + count[25] + count[27]
         + sqrt(2) * (count[21] + count[33]) + (1 + sqrt(2)) / 2 * (count[13] + count[23]);
}

typedef struct { int y, x; } Pt;
static i64 cross(Pt o, Pt a, Pt b) { return (i64)(a.y - o.y) * (b.x - o.x) - (i64)(a.x - o.x) * (b.y - o.y); }
static int by_yx(const void *a, const void *b)
{
    const Pt *p = a, *q = b;
    return p->y != q->y ? (p->y < q->y ? -1 : 1) : (p->x > q->x) - (p->x < q->x);
}
/* pixels whose centre lies in (or on) the convex hull of the object, a pixel being a diamond of half-diagonal 0.5 */
static double hull_area(const u8 *m, int h, int w)
{
    Pt *p = NEW_RAW(Pt, (size_t)h * 8), *hull = NEW_RAW(Pt, (size_t)h * 8 + 4);
    int n = 0;
    for (int y = 0; y < h; y++) {
        int a = -1, b = -1;
        for (int x = 0; x < w; x++) if (m[(size_t)y * (size_t)w + (size_t)x]) { if (a < 0) a = x; b = x; }
        if (a < 0) continue;
        p[n++] = (Pt){2 * y, 2 * a - 1}; p[n++] = (Pt){2 * y, 2 * b + 1};
        p[n++] = (Pt){2 * y - 1, 2 * a}; p[n++] = (Pt){2 * y - 1, 2 * b};
        p[n++] = (Pt){2 * y + 1, 2 * a}; p[n++] = (Pt){2 * y + 1, 2 * b};
    }
    qsort(p, (size_t)n, sizeof *p, by_yx);
    int k = 0;
    for (int i = 0; i < n; i++) { while (k >= 2 && cross(hull[k - 2], hull[k - 1], p[i]) <= 0) k--; hull[k++] = p[i]; }
    for (int i = n - 2, t = k + 1; i >= 0; i--) { while (k >= t && cross(hull[k - 2], hull[k - 1], p[i]) <= 0) k--; hull[k++] = p[i]; }
    k--;
    double area = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        bool in = true;
        Pt c = {2 * y, 2 * x};
        for (int i = 0; i < k && in; i++) in = cross(hull[i], hull[(i + 1) % k], c) >= 0;
        area += in;
    }
    mem_free(p); mem_free(hull);
    return area;
}

typedef struct { const i32 *lab; int w; Region *v; bool full; } PropJob;
static void prop_one(void *ctx, int i)
{
    PropJob *j = ctx;
    Region *r = &j->v[i];
    double m20 = 0, m02 = 0, m11 = 0;
    for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++)
        if (j->lab[(size_t)y * (size_t)j->w + (size_t)x] == r->label) {
            double dy = y - r->cy, dx = x - r->cx;
            m20 += dy * dy; m02 += dx * dx; m11 += dy * dx;
        }
    double a = m02 / r->area, c = m20 / r->area, b = -m11 / r->area;          /* inertia tensor [[a b][b c]] */
    double mid = (a + c) / 2, root = sqrt((a - c) * (a - c) / 4 + b * b);
    double l1 = MAX(mid + root, 0), l2 = MAX(mid - root, 0);
    r->major = 4 * sqrt(l1);
    r->minor = 4 * sqrt(l2);
    r->eccentricity = l1 == 0 ? 0 : sqrt(1 - l2 / l1);
    r->orientation = a - c == 0 ? (b < 0 ? M_PI / 4 : -M_PI / 4) : 0.5 * atan2(-2 * b, c - a);
    if (j->full) {
        int h = r->y1 - r->y0 + 2, w = r->x1 - r->x0 + 2;
        u8 *m = NEW(u8, (size_t)h * (size_t)w);
        for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++)
            m[(size_t)(y - r->y0 + 1) * (size_t)w + (size_t)(x - r->x0 + 1)] = j->lab[(size_t)y * (size_t)j->w + (size_t)x] == r->label;
        r->perimeter = perimeter_of(m, h, w);
        r->area_convex = hull_area(m, h, w);
        r->solidity = r->area / r->area_convex;
        mem_free(m);
    }
}

Regions region_props(const i32 *lab, int h, int w, bool full)
{
    size_t n = (size_t)h * (size_t)w;
    i32 m = max_label(lab, n);
    Region *all = NEW(Region, (size_t)m + 1);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = lab[(size_t)y * (size_t)w + (size_t)x];
        if (l <= 0) continue;
        Region *r = &all[l];
        if (!r->label) { r->label = l; r->y0 = y; r->x0 = x; r->x1 = x + 1; }
        r->y1 = y + 1;
        if (x < r->x0) r->x0 = x;
        if (x >= r->x1) r->x1 = x + 1;
        r->area++; r->cy += y; r->cx += x;
    }
    Regions out = {0};
    for (i32 l = 1; l <= m; l++) if (all[l].label) { all[l].cy /= all[l].area; all[l].cx /= all[l].area; PUSH(out, all[l]); }
    mem_free(all);
    PropJob j = {lab, w, out.v, full};
    parallel_for(out.n, prop_one, &j);
    return out;
}

/* ---- distances ---------------------------------------------------------------------------------- */
/* the feature transform of scipy.ndimage (Maurer et al.), including its choice between equally near pixels */
static void voronoi_line(i32 *fy, i32 *fx, int n, int stride, int other, bool along_y, int *g, int *ty, int *tx)
{
    int l = -1;
    for (int i = 0; i < n; i++) { ty[i] = fy[(size_t)i * (size_t)stride]; tx[i] = fx[(size_t)i * (size_t)stride]; }
    int *along = along_y ? ty : tx, *across = along_y ? tx : ty;
    for (int i = 0; i < n; i++) {
        if (ty[i] < 0) continue;
        double fd = along[i], wr = (double)(across[i] - other) * (across[i] - other);
        while (l >= 1) {
            int i1 = g[l], i2 = g[l - 1];
            double a = along[i1] - along[i2], b = fd - along[i1], c = a + b;
            double ur = (double)(across[i2] - other) * (across[i2] - other), vr = (double)(across[i1] - other) * (across[i1] - other);
            if (c * vr - b * ur - a * wr - a * b * c <= 0) break;
            l--;
        }
        g[++l] = i;
    }
    if (l < 0) return;
    int last = l;
    l = 0;
    for (int i = 0; i < n; i++) {
#define DIST(q) ((double)(along[q] - i) * (along[q] - i) + (double)(across[q] - other) * (across[q] - other))
        double d1 = DIST(g[l]);
        while (l < last) {
            double d2 = DIST(g[l + 1]);
            if (d1 <= d2) break;
            d1 = d2; l++;
        }
#undef DIST
        fy[(size_t)i * (size_t)stride] = ty[g[l]];
        fx[(size_t)i * (size_t)stride] = tx[g[l]];
    }
}

void edt(const u8 *mask, int h, int w, float *dist, i32 *nearest)
{
    size_t n = (size_t)h * (size_t)w;
    int m = MAX(h, w) + 1;
    i32 *fy = NEW_RAW(i32, n + 1), *fx = NEW_RAW(i32, n + 1);
    int *g = NEW(int, m), *ty = NEW(int, m), *tx = NEW(int, m);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        fy[i] = mask[i] ? -1 : y; fx[i] = mask[i] ? -1 : x;
    }
    for (int x = 0; x < w; x++) voronoi_line(fy + x, fx + x, h, w, x, true, g, ty, tx);
    for (int y = 0; y < h; y++) voronoi_line(fy + (size_t)y * (size_t)w, fx + (size_t)y * (size_t)w, w, 1, y, false, g, ty, tx);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        double dy = y - fy[i], dx = x - fx[i];
        if (fy[i] < 0) { if (dist) dist[i] = INFINITY; if (nearest) nearest[i] = -1; continue; }
        if (dist) dist[i] = (float)sqrt(dy * dy + dx * dx);
        if (nearest) nearest[i] = fy[i] * w + fx[i];
    }
    mem_free(fy); mem_free(fx); mem_free(g); mem_free(ty); mem_free(tx);
}

typedef struct { const i32 *lab; int h, w; float *dist; float *row; } EdtJob;
static void edt_row(void *ctx, int y)
{
    EdtJob *j = ctx;
    const i32 *v = j->lab + (size_t)y * (size_t)j->w;
    float *r = j->row + (size_t)y * (size_t)j->w;
    int w = j->w;
    for (int a = 0; a < w;) {
        int b = a;
        while (b < w && v[b] == v[a]) b++;
        for (int x = a; x < b; x++) {
            float left = a ? (float)(x - a + 1) : INFINITY, right = b < w ? (float)(b - x) : INFINITY;
            r[x] = v[a] ? MIN(left, right) : 0;
        }
        a = b;
    }
}
static void edt_col(void *ctx, int x)
{
    EdtJob *j = ctx;
    int h = j->h;
    size_t w = (size_t)j->w;
#define V(y) j->lab[(size_t)(y) * w + (size_t)x]
#define R(y) j->row[(size_t)(y) * w + (size_t)x]
    for (int a = 0; a < h;) {
        int b = a;
        while (b < h && V(b) == V(a)) b++;
        for (int y = a; y < b; y++) {
            if (!V(a)) { j->dist[(size_t)y * w + (size_t)x] = 0; continue; }
            float best = R(y) * R(y);
            if (a) best = MIN(best, (float)(y - a + 1) * (float)(y - a + 1));
            if (b < h) best = MIN(best, (float)(b - y) * (float)(b - y));
            for (int s = 1; (float)s * (float)s < best && (y - s >= a || y + s < b); s++) {
                if (y - s >= a) { float q = R(y - s) * R(y - s) + (float)s * (float)s; if (q < best) best = q; }
                if (y + s < b) { float q = R(y + s) * R(y + s) + (float)s * (float)s; if (q < best) best = q; }
            }
            j->dist[(size_t)y * w + (size_t)x] = sqrtf(best);
        }
        a = b;
    }
#undef V
#undef R
}
void edt_labels(const i32 *lab, int h, int w, float *dist)
{
    EdtJob j = {lab, h, w, dist, NEW_RAW(float, (size_t)h * (size_t)w + 1)};
    parallel_for(h, edt_row, &j);
    parallel_for(w, edt_col, &j);
    mem_free(j.row);
}

/* ---- resampling --------------------------------------------------------------------------------- */
/* cubic B-spline coefficients of a line, mirrored at the ends (scipy.ndimage.spline_filter1d) */
static void spline_line(double *c, int n, int step)
{
#define C(i) c[(size_t)(i) * (size_t)step]
    if (n < 2) return;
    const double z = sqrt(3) - 2;
    double gain = (1 - z) * (1 - 1 / z), zi = z, zn = pow(z, n - 1);
    for (int i = 0; i < n; i++) C(i) *= gain;
    double s = C(0) + zn * C(n - 1);
    for (int i = 1; i < n - 1; i++) { s += zi * (C(i) + zn * C(n - 1 - i)); zi *= z; }
    C(0) = s / (1 - zn * zn);
    for (int i = 1; i < n; i++) C(i) += z * C(i - 1);
    C(n - 1) = (z * C(n - 2) + C(n - 1)) * z / (z * z - 1);
    for (int i = n - 2; i >= 0; i--) C(i) = z * (C(i + 1) - C(i));
#undef C
}

typedef struct { int at[4]; double w[4]; bool out; } Tap;
static Tap *zoom_taps(int n, int o, int order)
{
    Tap *t = NEW(Tap, o + 1);
    double zoom = o > 1 ? (double)(n - 1) / (double)(o - 1) : 1;
    for (int i = 0; i < o; i++) {
        double c = zoom * i;
        if (c < 0 || c > n - 1) { t[i].out = true; continue; }
        int first = (int)floor(c) - order / 2;
        double y = c - floor(c), z = 1 - y;
        if (order == 1) { t[i].w[0] = 1 - y; t[i].w[1] = y; }
        else {
            t[i].w[1] = (y * y * (y - 2) * 3 + 4) / 6;
            t[i].w[2] = (z * z * (z - 2) * 3 + 4) / 6;
            t[i].w[0] = z * z * z / 6;
            t[i].w[3] = 1 - t[i].w[0] - t[i].w[1] - t[i].w[2];
        }
        for (int k = 0; k <= order; k++) {
            int p = first + k, period = 2 * (n - 1);
            if (n == 1) p = 0;
            else { if (p < 0) p = -p; p %= period; if (p > n - 1) p = period - p; }
            t[i].at[k] = p;
        }
    }
    return t;
}

typedef struct { const float *in; double *c; int h, w, oh, ow, order; Tap *ty, *tx; float *out; } ZoomJob;
static void zoom_row(void *ctx, int y)
{
    ZoomJob *j = ctx;
    float *o = j->out + (size_t)y * (size_t)j->ow;
    Tap ty = j->ty[y];
    for (int x = 0; x < j->ow; x++) {
        Tap tx = j->tx[x];
        if (ty.out || tx.out) { o[x] = 0; continue; }
        double s = 0;
        for (int a = 0; a <= j->order; a++) for (int b = 0; b <= j->order; b++) {
            size_t i = (size_t)ty.at[a] * (size_t)j->w + (size_t)tx.at[b];
            s += (j->c ? j->c[i] : (double)j->in[i]) * ty.w[a] * tx.w[b];
        }
        o[x] = (float)s;
    }
}
static void spline_row(void *ctx, int y) { ZoomJob *j = ctx; spline_line(j->c + (size_t)y * (size_t)j->w, j->w, 1); }
static void spline_col(void *ctx, int x) { ZoomJob *j = ctx; spline_line(j->c + x, j->h, j->w); }

float *zoom_f32(const float *v, int h, int w, int oh, int ow, int order)
{
    size_t n = (size_t)h * (size_t)w;
    ZoomJob j = {v, NULL, h, w, oh, ow, order, zoom_taps(h, oh, order), zoom_taps(w, ow, order), NEW_RAW(float, (size_t)oh * (size_t)ow + 1)};
    if (order == 3) {
        j.c = NEW_RAW(double, n + 1);
        for (size_t i = 0; i < n; i++) j.c[i] = v[i];
        parallel_for(w, spline_col, &j);
        parallel_for(h, spline_row, &j);
    }
    parallel_for(oh, zoom_row, &j);
    mem_free(j.c); mem_free(j.ty); mem_free(j.tx);
    return j.out;
}

/* ---- filters ------------------------------------------------------------------------------------ */
Kernel gauss_kernel(double sigma, int order, double truncate)
{
    Kernel k;
    k.radius = (int)(truncate * sigma + 0.5);
    int n = 2 * k.radius + 1;
    k.w = NEW(double, n);
    double sum = 0, s2 = sigma * sigma;
    for (int i = 0; i < n; i++) { double x = i - k.radius; k.w[i] = exp(-0.5 / s2 * x * x); sum += k.w[i]; }
    for (int i = 0; i < n; i++) {
        double x = i - k.radius;
        k.w[i] /= sum;
        if (order == 2) k.w[i] *= x * x / (s2 * s2) - 1 / s2;
    }
    return k;
}

static int edge_at(int i, int n, Edge e)
{
    if (e == EDGE_NEAREST) return CLAMP(i, 0, n - 1);
    int p = 2 * n;
    i %= p;
    if (i < 0) i += p;
    return i < n ? i : p - 1 - i;
}

/* symmetric kernels only */
void filter_planes_yx(const double *in, double *out, int h, int w, Kernel ky, Kernel kx, Edge e)
{
    double *line = NEW_RAW(double, w + 2 * kx.radius + 1), *row = line + kx.radius;
    for (int y = 0; y < h; y++) {
        const double *c = in + (size_t)y * (size_t)w;
        double k0 = ky.w[ky.radius];
        for (int x = 0; x < w; x++) row[x] = k0 * c[x];
        for (int r = 1; r <= ky.radius; r++) {
            const double *a = in + (size_t)edge_at(y - r, h, e) * (size_t)w, *b = in + (size_t)edge_at(y + r, h, e) * (size_t)w;
            double k = ky.w[ky.radius + r];
            for (int x = 0; x < w; x++) row[x] += k * (a[x] + b[x]);
        }
        for (int r = 1; r <= kx.radius; r++) { row[-r] = row[edge_at(-r, w, e)]; row[w - 1 + r] = row[edge_at(w - 1 + r, w, e)]; }
        double *o = out + (size_t)y * (size_t)w;
        k0 = kx.w[kx.radius];
        for (int x = 0; x < w; x++) o[x] = k0 * row[x];
        for (int r = 1; r <= kx.radius; r++) {
            double k = kx.w[kx.radius + r];
            for (int x = 0; x < w; x++) o[x] += k * (row[x - r] + row[x + r]);
        }
    }
    mem_free(line);
}
