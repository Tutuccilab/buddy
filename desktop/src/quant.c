/* quant.c - counting (steps 3b and 5): spots per cell, mother and bud, the flags for napari and the cell-cycle phases.

   The numbers are computed the way Python computes them, step for step, because the tables must come out the same to
   the last digit. Where Python's result depends on the order of a sum (NumPy calls OpenBLAS for the moments of a
   cell and for its perimeter), the order of OpenBLAS on today's PCs is followed (its "Haswell" kernels: Intel since
   2013 without AVX-512 and AMD Zen, one thread). Python itself gives other last digits of eccentricity, axis lengths,
   orientation and perimeter on other processors, see tests/compare_quant.py. The comments say which Python line
   each part stands for. */
#define __USE_MINGW_ANSI_STDIO 1            /* printf and strtod that round correctly on Windows too */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "quant.h"
#include "imgproc.h"

/* sums below must be done exactly as written: a*b+c must not become one fused operation */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

/* x ** 2 in Python is pow(x, 2.) of the C library, which is sometimes one last bit away from x * x. The compiler would
   replace a direct pow(x, 2.) by x * x, so it is called through a pointer. */
static double (*volatile power)(double, double) = pow;

#ifdef _WIN32
#define LINE_END "\r\n"                     /* pandas writes os.linesep */
#else
#define LINE_END "\n"
#endif

/* ================================================================================================= tables */
static int add_col(CellTable *t, const char *name, bool is_float) {
    QuantCol c = { str_dup(name), is_float, NEW(double, (size_t)t->rows + 1) };
    PUSH(*t, c);
    return t->n - 1;
}
int cell_col(const CellTable *t, const char *name) {
    for (int i = 0; i < t->n; i++) if (!strcmp(t->v[i].name, name)) return i;
    return -1;
}
void cell_table_free(CellTable *t) {
    for (int i = 0; i < t->n; i++) { mem_free(t->v[i].name); mem_free(t->v[i].v); }
    mem_free(t->v);
    memset(t, 0, sizeof *t);
}
static const double *need_col(const CellTable *t, const char *name) {
    int c = cell_col(t, name);
    if (c < 0) fail("the table of counts has no column \"%s\"", name);
    return t->v[c].v;
}

/* a number with a fixed count of decimals, as Python's f"{v:.1f}" */
static void add_fixed(Buf *b, double v, int decimals) {
    char s[400];
    if (isnan(v)) { buf_str(b, "nan"); return; }
    if (isinf(v)) { buf_str(b, v < 0 ? "-inf" : "inf"); return; }
    snprintf(s, sizeof s, "%.*f", decimals, v);
    buf_str(b, s);
}
static void add_int(Buf *b, i64 v) {
    char s[32];
    snprintf(s, sizeof s, "%lld", (long long)v);
    buf_str(b, s);
}
/* one number of a CSV file: floats as Python's repr, nothing for NaN */
static void add_number(Buf *b, double v, bool is_float, bool first) {
    char s[40];
    if (!first) buf_str(b, ",");
    if (!is_float) add_int(b, (i64)v);
    else if (!isnan(v)) buf_str(b, py_repr(v, s));
}
/* Python's round(v, decimals): the nearest decimal number, read back */
static double py_round(double v, int decimals) {
    char s[400];
    if (!isfinite(v)) return v;
    snprintf(s, sizeof s, "%.*f", decimals, v);
    return strtod(s, NULL);
}

char *cell_table_csv(const CellTable *t) {
    Buf b = {0};
    for (int c = 0; c < t->n; c++) csv_field(&b, t->v[c].name, c == 0);
    buf_str(&b, LINE_END);
    for (int r = 0; r < t->rows; r++) {
        for (int c = 0; c < t->n; c++) add_number(&b, t->v[c].v[r], t->v[c].is_float, c == 0);
        buf_str(&b, LINE_END);
    }
    return b.v;
}
void quant_write_text(const char *path, const char *text) { file_write(path, text, strlen(text)); }

/* The number parser of pandas.read_csv (precise_xstrtod in pandas' tokenizer.c). It keeps 17 digits and scales with
   one multiplication or division, so that some numbers come out one last bit away from the nearest double: the
   flags and phases are computed from what pandas read, so the same is done here. */
static double pandas_strtod(const char *p, bool *ok) {
    static double e[309];
    static bool ready;
    if (!ready) { for (int i = 0; i <= 308; i++) { char s[16]; snprintf(s, sizeof s, "1e%d", i); e[i] = strtod(s, NULL); } ready = true; }
    const int max_digits = 17;
    bool negative = false;
    double number = 0;
    int exponent = 0, num_digits = 0, num_decimals = 0;
    *ok = false;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { negative = true; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') {
        if (num_digits < max_digits) { number = number * 10. + (*p - '0'); num_digits++; }
        else exponent++;
        p++;
    }
    if (*p == '.') {
        p++;
        while (num_digits < max_digits && *p >= '0' && *p <= '9') { number = number * 10. + (*p - '0'); p++; num_digits++; num_decimals++; }
        while (*p >= '0' && *p <= '9') p++;
        exponent -= num_decimals;
    }
    if (num_digits == 0) return 0;
    if (negative) number = -number;
    if (*p == 'e' || *p == 'E') {
        bool minus = false;
        int n = 0;
        p++;
        if (*p == '-') { minus = true; p++; } else if (*p == '+') p++;
        if (!(*p >= '0' && *p <= '9')) return 0;
        while (*p >= '0' && *p <= '9') { if (n < 100000) n = n * 10 + (*p - '0'); p++; }
        exponent += minus ? -n : n;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p) return 0;
    *ok = true;
    if (exponent > 308) return negative ? -HUGE_VAL : HUGE_VAL;
    if (exponent > 0) number *= e[exponent];
    else if (exponent < -308) {
        if (exponent < -616) number = 0;
        else { number /= e[-308 - exponent]; number /= e[308]; }
    } else number /= e[-exponent];
    return number;
}
static bool is_whole(const char *s) {
    if (*s == '-' || *s == '+') s++;
    if (!*s || strlen(s) > 18) return false;
    for (; *s; s++) if (*s < '0' || *s > '9') return false;
    return true;
}
static double text_number(const char *s) {
    bool ok;
    double v = pandas_strtod(s, &ok);
    if (ok) return v;
    const char *p = s;
    bool minus = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if (str_eqi(p, "inf") || str_eqi(p, "infinity")) return minus ? -HUGE_VAL : HUGE_VAL;
    return NAN;                                               /* empty, nan, NA, text */
}
CellTable cell_table_read(const char *path) {
    Csv c = csv_read(path);
    CellTable t = { .rows = c.rows };
    for (int k = 0; k < c.names.n; k++) {
        bool whole = c.rows > 0;
        for (int r = 0; r < c.rows && whole; r++) whole = is_whole(c.cell[r][k]);
        int col = add_col(&t, c.names.v[k], !whole);
        for (int r = 0; r < c.rows; r++) t.v[col].v[r] = whole ? (double)strtoll(c.cell[r][k], NULL, 10) : text_number(c.cell[r][k]);
    }
    for (int r = 0; r < c.rows; r++) { for (int k = 0; k < c.names.n; k++) mem_free(c.cell[r][k]); mem_free(c.cell[r]); }
    for (int k = 0; k < c.names.n; k++) mem_free(c.names.v[k]);
    mem_free(c.names.v); mem_free(c.cell);
    return t;
}

/* ================================================================================================= shape of the cells */
/* skimage.measure.regionprops_table(labels, properties=[label, bbox, area, eccentricity, axis_minor_length,
   axis_major_length, orientation, perimeter, solidity]) */
typedef struct { i32 label; int y0, x0, y1, x1; double area, eccentricity, minor, major, orientation, perimeter, solidity; } Shape;
typedef struct { Shape *v; int n; } Shapes;

/* a * b + c rounded once (what the FMA instruction of the processor gives), without needing that instruction:
   the product is split into two doubles that hold it exactly (Dekker), the last sum is rounded "to odd" so that
   rounding twice cannot go wrong (Boldo and Melquiond). */
static double fused(double a, double b, double c) {
    if (a == 0 || b == 0) return a * b + c;
    double p = a * b;
    if (!isfinite(p) || !isfinite(c)) return p + c;
    const double split = 134217729.;                          /* 2^27 + 1 */
    double ta = a * split, ah = ta - (ta - a), al = a - ah;
    double tb = b * split, bh = tb - (tb - b), bl = b - bh;
    double e = ((ah * bh - p) + ah * bl + al * bh) + al * bl; /* a * b = p + e exactly */
    double s = p + c, z = s - p, t = (p - (s - z)) + (c - z); /* p + c = s + t exactly */
    double u = t + e, y = u - t, v = (t - (u - y)) + (e - y); /* t + e = u + v exactly */
    if (v != 0) {
        u64 bits;
        memcpy(&bits, &u, 8);
        if (!(bits & 1)) {                                    /* make the last bit odd, towards v */
            if ((v > 0) == (u > 0)) bits++; else bits--;
            memcpy(&u, &bits, 8);
        }
    }
    return s + u;
}

/* OpenBLAS adds the products of a long row in parts of at most 256 (512 or more: parts of 256; in between: two
   halves), each part from zero, and then adds the parts: sum_parts() gives the borders of those parts. */
static int next_part(int done, int n) {
    int left = n - done;
    if (left >= 512) return done + 256;
    if (left > 256) return done + (left / 2 + 3) / 4 * 4;
    return n;
}

/* the perimeter of skimage (perimeter(image, 4)): border pixels counted by the pattern of their neighbours.
   m has a rim of one empty pixel; h and w include it. */
static double perimeter_of(const u8 *m, int h, int w) {
    static const int kernel[3][3] = {{10, 2, 10}, {2, 1, 2}, {10, 2, 10}};
    u8 *edge = NEW(u8, (size_t)h * (size_t)w);
#define M(y, x) m[(size_t)(y) * (size_t)w + (size_t)(x)]
#define B(y, x) edge[(size_t)(y) * (size_t)w + (size_t)(x)]
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++)
        B(y, x) = M(y, x) && !(M(y - 1, x) && M(y + 1, x) && M(y, x - 1) && M(y, x + 1));
    double count[50] = {0}, weight[50] = {0};
    for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) {
        int s = 0;
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) s += kernel[j + 1][i + 1] * B(y + j, x + i);
        count[s]++;
    }
#undef M
#undef B
    mem_free(edge);
    static const int one[] = {5, 7, 15, 17, 25, 27};
    for (int i = 0; i < COUNT(one); i++) weight[one[i]] = 1;
    weight[21] = weight[33] = sqrt(2);
    weight[13] = weight[23] = (1 + sqrt(2)) / 2;
    /* perimeter_histogram @ perimeter_weights: the dot product of OpenBLAS. 16 numbers per round go into 4 x 4
       partial sums (fused multiply-add), which are added in pairs at the end; the last 2 of the 50 follow one by one. */
    double acc[4][4] = {{0}};
    for (int i = 0; i < 48; i++) acc[i / 4 % 4][i % 4] = fused(count[i], weight[i], acc[i / 4 % 4][i % 4]);
    double two[4][2];
    for (int j = 0; j < 4; j++) { two[j][0] = acc[j][0] + acc[j][2]; two[j][1] = acc[j][1] + acc[j][3]; }
    double a = (two[0][0] + two[1][0]) + (two[2][0] + two[3][0]), b = (two[0][1] + two[1][1]) + (two[2][1] + two[3][1]);
    double dot = a + b;
    for (int i = 48; i < 50; i++) dot += weight[i] * count[i];
    return dot;
}

/* the two eigenvalues of [[a, b], [b, c]] as LAPACK finds them (numpy.linalg.eigvalsh: dsterf / dlae2), largest first */
static void eigenvalues(double a, double b, double c, double *l1, double *l2) {
    const double eps = 2.220446049250313e-16;
    double rt1, rt2;
    if (fabs(b) <= sqrt(fabs(a)) * sqrt(fabs(c)) * eps || b * b <= eps * eps * fabs(a * c)) { rt1 = a; rt2 = c; }
    else {
        double sm = a + c, df = a - c, adf = fabs(df), tb = b + b, ab = fabs(tb), rt;
        double acmx = fabs(a) > fabs(c) ? a : c, acmn = fabs(a) > fabs(c) ? c : a;
        b = fabs(b);
        if (adf > ab) rt = adf * sqrt(1. + (ab / adf) * (ab / adf));
        else if (adf < ab) rt = ab * sqrt(1. + (adf / ab) * (adf / ab));
        else rt = ab * sqrt(2.);
        if (sm < 0) { rt1 = .5 * (sm - rt); rt2 = (acmx / rt1) * acmn - (b / rt1) * b; }
        else if (sm > 0) { rt1 = .5 * (sm + rt); rt2 = (acmx / rt1) * acmn - (b / rt1) * b; }
        else { rt1 = .5 * rt; rt2 = -.5 * rt; }
    }
    if (rt1 < 0) rt1 = 0;                                     /* np.clip(eigvals, 0, None) */
    if (rt2 < 0) rt2 = 0;
    *l1 = MAX(rt1, rt2); *l2 = MIN(rt1, rt2);
}

typedef struct { const i32 *lab; int w; const Region *r; Shape *out; } ShapeJob;
static void shape_one(void *ctx, int i) {
    ShapeJob *j = ctx;
    const Region *r = &j->r[i];
    Shape *s = &j->out[i];
    int h = r->y1 - r->y0, w = r->x1 - r->x0;
    u8 *m = NEW(u8, (size_t)(h + 2) * (size_t)(w + 2));       /* the object with an empty rim */
#define M(y, x) m[(size_t)((y) + 1) * (size_t)(w + 2) + (size_t)((x) + 1)]
    double m00 = 0, m10 = 0, m01 = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
        if (j->lab[(size_t)(y + r->y0) * (size_t)j->w + (size_t)(x + r->x0)] == r->label) { M(y, x) = 1; m00++; m10 += y; m01 += x; }
    /* moments_central(image, centroid_local): two matrix products, first over y for every column, then over x.
       dy and dx are powers of (index - centre), from pow() as in NumPy;
       the sums run in the order of the index, the second one with fused multiply-add. */
    double cy = m10 / m00, cx = m01 / m00;
    double *s0 = NEW(double, (size_t)w + 1), *s1 = NEW(double, (size_t)w + 1), *s2 = NEW(double, (size_t)w + 1);
    if (w == 1 && h > 1) {
        /* one column: NumPy then calls the matrix-vector product, which adds 4 rows at a time as (0 + 2) + (1 + 3),
           then a last pair, then a last single row */
        int y = 0;
        double v0[4], v1[4], v2[4];
#define ROW(k) do { bool on = M(y + (k), 0); double dy = (double)(y + (k)) - cy; v0[k] = on; v1[k] = on ? dy : 0; v2[k] = on ? power(dy, 2.) : 0; } while (0)
        for (; y + 4 <= h; y += 4) {
            for (int k = 0; k < 4; k++) ROW(k);
            s0[0] += (v0[0] + v0[2]) + (v0[1] + v0[3]); s1[0] += (v1[0] + v1[2]) + (v1[1] + v1[3]); s2[0] += (v2[0] + v2[2]) + (v2[1] + v2[3]);
        }
        if (h - y >= 2) { ROW(0); ROW(1); s0[0] += v0[0] + v0[1]; s1[0] += v1[0] + v1[1]; s2[0] += v2[0] + v2[1]; y += 2; }
        if (h - y == 1) { ROW(0); s0[0] += v0[0]; s1[0] += v1[0]; s2[0] += v2[0]; }
#undef ROW
    } else for (int x = 0; x < w; x++) {
        bool last_odd = w % 2 && x == w - 1;                  /* OpenBLAS: a last single column is added in 4 partial sums */
        for (int a = 0, b; a < h; a = b) {
            b = next_part(a, h);
            double p0[4] = {0}, p1[4] = {0}, p2[4] = {0};
            int eight = a + ((b - a) & ~7);
            for (int y = a; y < b; y++) if (M(y, x)) {
                int k = last_odd && y < eight ? (y - a) % 4 : 0;
                double dy = (double)y - cy;
                p0[k] += 1; p1[k] += dy; p2[k] += power(dy, 2.);
            }
            s0[x] += (p0[0] + p0[1]) + (p0[2] + p0[3]); s1[x] += (p1[0] + p1[1]) + (p1[2] + p1[3]); s2[x] += (p2[0] + p2[1]) + (p2[2] + p2[3]);
        }
    }
    double mu20 = 0, mu02 = 0, mu11 = 0;
    for (int a = 0, b; a < w; a = b) {
        b = next_part(a, w);
        double p20 = 0, p02 = 0, p11 = 0;
        for (int x = a; x < b; x++) {
            double dx = (double)x - cx;
            p20 += s2[x];
            p02 = fused(s0[x], power(dx, 2.), p02);
            p11 = fused(s1[x], dx, p11);
        }
        mu20 += p20; mu02 += p02; mu11 += p11;
    }
    /* inertia_tensor(): [[a, b], [b, c]] */
    double sum = mu20 + mu02, a = (sum - mu20) / m00, c = (sum - mu02) / m00, b = -mu11 / m00, l1, l2;
    eigenvalues(a, b, c, &l1, &l2);
    s->label = r->label; s->y0 = r->y0; s->x0 = r->x0; s->y1 = r->y1; s->x1 = r->x1;
    s->area = m00;
    s->major = 4 * sqrt(l1);
    s->minor = 4 * sqrt(l2);
    s->eccentricity = l1 == 0 ? 0 : sqrt(1 - l2 / l1);
    s->orientation = a - c == 0 ? (b < 0 ? M_PI / 4. : -M_PI / 4.) : 0.5 * atan2(-2 * b, c - a);
    s->perimeter = perimeter_of(m, h + 2, w + 2);
    s->solidity = m00 / r->area_convex;
#undef M
    mem_free(m); mem_free(s0); mem_free(s1); mem_free(s2);
}
static Shapes shapes_of(const i32 *lab, int h, int w) {
    Regions r = region_props(lab, h, w, true);                /* bounding boxes and the area of the convex hull */
    Shapes s = { NEW(Shape, (size_t)r.n + 1), r.n };
    ShapeJob j = { lab, w, r.v, s.v };
    parallel_for(r.n, shape_one, &j);
    mem_free(r.v);
    return s;
}

/* ================================================================================================= spots per cell */
typedef struct { i64 nuclei, spots, dense_regions, decomposed, tx, nascent; } Tally;

static i32 *labels_of(Arr a, int h, int w, const char *what) {
    if (a.d != 1 || a.h != h || a.w != w) fail("%s: %d x %d x %d pixels, but the cell masks have %d x %d", what, a.d, a.h, a.w, h, w);
    if (a.type == F32 || a.type == F64) fail("%s: labels must be whole numbers", what);
    size_t n = (size_t)h * (size_t)w;
    i32 *v = NEW_RAW(i32, n + 1);
    for (size_t i = 0; i < n; i++) {
        double x = arr_get(a, i);
        if (x < 0 || x > 2000000000.) fail("%s: label %.0f cannot be used", what, x);
        v[i] = (i32)x;
    }
    return v;
}

/* count_spots() of spot_assignment.py: spots and dense regions of one channel, per label of mask */
static void tally_spots(const i32 *mask, const i32 *nucleus, int h, int w, Table spots, Table dense, const u8 *known, i32 top, Tally *t) {
    for (int part = 0; part < 2; part++) {
        Table rows = part ? dense : spots;
        if (!rows.n) continue;
        if (rows.cols < (part ? 4 : 3)) fail("the table of %s has %d columns (z, y, x%s are needed)", part ? "dense regions" : "spots", rows.cols, part ? ", number of RNAs" : "");
        for (int r = 0; r < rows.n; r++) {
            const i64 *row = rows.v + (size_t)r * (size_t)rows.cols;
            i64 y = row[1], x = row[2], number = part ? row[3] : 1;
            if (y < 0) y += h;                                /* a negative index counts from the end in Python */
            if (x < 0) x += w;
            if (y < 0 || y >= h || x < 0 || x >= w) fail("a spot at y %lld, x %lld lies outside the image (%d x %d)", (long long)row[1], (long long)row[2], h, w);
            i32 cell = mask[(size_t)y * (size_t)w + (size_t)x];
            if (cell > top || !known[cell]) fail("the cell masks have no background (label 0), spots outside cells cannot be counted");
            if (number == 1) t[cell].spots += number;
            else {
                t[cell].dense_regions++;
                t[cell].decomposed += number;
                if (nucleus[(size_t)y * (size_t)w + (size_t)x] > 0) { t[cell].tx++; t[cell].nascent += number; }   /* in the nucleus: a transcription site */
            }
        }
    }
}

/* count_nuclei(): the nucleus of every label counts for the cell that lies under its centre */
static void tally_nuclei(const i32 *mask, const i32 *nucleus, int h, int w, const u8 *known, i32 top, Tally *t) {
    size_t n = (size_t)h * (size_t)w;
    i32 m = max_label(nucleus, n);
    double *count = NEW(double, (size_t)m + 1), *sy = NEW(double, (size_t)m + 1), *sx = NEW(double, (size_t)m + 1);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        i32 l = nucleus[(size_t)y * (size_t)w + (size_t)x];
        if (l > 0) { count[l]++; sy[l] += y; sx[l] += x; }
    }
    for (i32 l = 1; l <= m; l++) if (count[l] > 0) {
        int y = (int)(sy[l] / count[l]), x = (int)(sx[l] / count[l]);
        i32 cell = mask[(size_t)y * (size_t)w + (size_t)x];
        if (cell > top || !known[cell]) fail("the cell masks have no background (label 0), nuclei outside cells cannot be counted");
        t[cell].nuclei++;
    }
    mem_free(count); mem_free(sy); mem_free(sx);
}

/* NumPy's sum of floats: in blocks of at most 128 with 8 partial sums (np.mean of a float image) */
#define PAIRWISE(NAME, T) \
static T NAME(const T *a, size_t n) { \
    if (n < 8) { T r = 0; for (size_t i = 0; i < n; i++) r += a[i]; return r; } \
    if (n <= 128) { \
        T r[8], res; size_t i; \
        for (int k = 0; k < 8; k++) r[k] = a[k]; \
        for (i = 8; i < n - n % 8; i += 8) for (int k = 0; k < 8; k++) r[k] += a[i + (size_t)k]; \
        res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); \
        for (; i < n; i++) res += a[i]; \
        return res; \
    } \
    size_t half = n / 2; \
    half -= half % 8; \
    return NAME(a, half) + NAME(a + half, n - half); \
}
PAIRWISE(pairwise_f32, float)
PAIRWISE(pairwise_f64, double)

/* regionprops_table(labels, dapi, properties=[label, area, mean_intensity]): area[l] and mean[l] for every label (area 0 = absent) */
static void nucleus_props(const i32 *lab, Arr dapi, int h, int w, i32 top, double *area, double *mean) {
    size_t n = (size_t)h * (size_t)w;
    if (dapi.d != 1 || dapi.h != h || dapi.w != w) fail("the DAPI projection has %d x %d x %d pixels, but the cell masks have %d x %d", dapi.d, dapi.h, dapi.w, h, w);
    if (dapi.type != F32 && dapi.type != F64) {               /* whole numbers: the sum is exact */
        double *sum = NEW(double, (size_t)top + 1);
        for (size_t i = 0; i < n; i++) if (lab[i] > 0) { area[lab[i]]++; sum[lab[i]] += arr_get(dapi, i); }
        for (i32 l = 1; l <= top; l++) if (area[l] > 0) mean[l] = sum[l] / area[l];
        mem_free(sum);
        return;
    }
    /* floats: the pixels of every label in reading order, summed as NumPy does */
    size_t *start = NEW(size_t, (size_t)top + 2), *at = NEW(size_t, (size_t)top + 2);
    for (size_t i = 0; i < n; i++) if (lab[i] > 0) { area[lab[i]]++; start[lab[i] + 1]++; }
    for (i32 l = 1; l <= top; l++) start[l + 1] += start[l];
    memcpy(at, start, sizeof(size_t) * ((size_t)top + 2));
    bool single = dapi.type == F32;
    float *f = single ? NEW(float, start[top + 1] + 1) : NULL;
    double *d = single ? NULL : NEW(double, start[top + 1] + 1);
    for (size_t i = 0; i < n; i++) if (lab[i] > 0) {
        size_t k = at[lab[i]]++;
        if (single) f[k] = ((const float *)dapi.p)[i]; else d[k] = ((const double *)dapi.p)[i];
    }
    for (i32 l = 1; l <= top; l++) {
        size_t a = start[l], c = start[l + 1] - a;
        if (!c) continue;
        if (single) { float s = pairwise_f32(f + a, c); mean[l] = (double)(float)(s / (float)c); }
        else mean[l] = pairwise_f64(d + a, c) / (double)c;
    }
    mem_free(start); mem_free(at); mem_free(f); mem_free(d);
}

/* what stays the same for every channel of an image */
typedef struct {
    int h, w, rows;
    i32 top;                                                  /* largest label */
    i32 *mask, *bud, *nucleus;                                /* bud = NULL: no bud compartment */
    u8 *known;                                                /* labels that occur in mask (also 0) */
    Shapes cells, buds;
    double *mother_area, *mother_mean, *bud_area, *bud_mean;  /* nuclei, per label */
} Prepared;

static Prepared prepare(Arr cell_masks, const Arr *bud_labels, Arr nucleus_labels, Arr dapi) {
    Prepared p = { .h = cell_masks.h, .w = cell_masks.w };
    int h = p.h, w = p.w;
    size_t n = (size_t)h * (size_t)w;
    p.mask = labels_of(cell_masks, h, w, "cell masks");
    p.nucleus = labels_of(nucleus_labels, h, w, "nucleus masks");
    if (bud_labels) p.bud = labels_of(*bud_labels, h, w, "bud masks");
    p.top = max_label(p.mask, n);
    p.known = NEW(u8, (size_t)p.top + 1);
    for (size_t i = 0; i < n; i++) p.known[p.mask[i]] = 1;
    if (p.bud) for (size_t i = 0; i < n; i++) if (p.bud[i] && p.bud[i] != p.mask[i]) fail("bud masks: a bud pixel does not carry the label of its cell");
    if (!p.known[0]) fail("the cell masks have no background (label 0)");
    p.cells = shapes_of(p.mask, h, w);
    p.rows = p.cells.n;
    if (!p.rows) fail("the cell masks are empty: there are no cells to count spots in");
    /* nuclei of the mother (the cell without its bud) and of the bud, with their DAPI signal */
    i32 *part = NEW_RAW(i32, n + 1);
    p.mother_area = NEW(double, (size_t)p.top + 1); p.mother_mean = NEW(double, (size_t)p.top + 1);
    for (size_t i = 0; i < n; i++) part[i] = p.nucleus[i] > 0 && !(p.bud && p.bud[i]) ? p.mask[i] : 0;
    nucleus_props(part, dapi, h, w, p.top, p.mother_area, p.mother_mean);
    if (p.bud) {
        p.buds = shapes_of(p.bud, h, w);
        p.bud_area = NEW(double, (size_t)p.top + 1); p.bud_mean = NEW(double, (size_t)p.top + 1);
        for (size_t i = 0; i < n; i++) part[i] = p.nucleus[i] > 0 ? p.bud[i] : 0;
        nucleus_props(part, dapi, h, w, p.top, p.bud_area, p.bud_mean);
    }
    mem_free(part);
    return p;
}
static void prepared_free(Prepared *p) {
    mem_free(p->mask); mem_free(p->bud); mem_free(p->nucleus); mem_free(p->known); mem_free(p->cells.v); mem_free(p->buds.v);
    mem_free(p->mother_area); mem_free(p->mother_mean); mem_free(p->bud_area); mem_free(p->bud_mean);
}

/* the columns of regionprops_table; rows: the row of every shape, missing: a row without a shape gets 0.0 and the
   whole numbers of the bounding box are then written as floats (pandas: a column with a gap cannot hold integers) */
static void shape_columns(CellTable *t, Shapes s, const int *row_of, const char *suffix, bool missing) {
    static const char *const names[] = { "bbox-0", "bbox-1", "bbox-2", "bbox-3", "area", "eccentricity", "axis_minor_length",
                                         "axis_major_length", "orientation", "perimeter", "solidity" };
    int first = t->n;
    for (int k = 0; k < COUNT(names); k++) { char *name = str_fmt("%s%s", names[k], suffix); add_col(t, name, k >= 4 || missing); mem_free(name); }
    for (int i = 0; i < s.n; i++) {
        const Shape *a = &s.v[i];
        double v[] = { a->y0, a->x0, a->y1, a->x1, a->area, a->eccentricity, a->minor, a->major, a->orientation, a->perimeter, a->solidity };
        for (int k = 0; k < COUNT(names); k++) t->v[first + k].v[row_of[a->label]] = v[k];
    }
}
/* count, area and mean intensity of the nuclei per cell: groupby('label').agg(count, sum, mean) of one region per label */
static void nucleus_columns(CellTable *t, const Prepared *p, const double *area, const double *mean, const char *count_name, const char *area_name, const char *mean_name) {
    bool missing = false;
    for (int r = 0; r < p->rows; r++) if (!(area[p->cells.v[r].label] > 0)) missing = true;
    int c = add_col(t, count_name, missing);
    add_col(t, area_name, true); add_col(t, mean_name, true);
    for (int r = 0; r < p->rows; r++) {
        i32 l = p->cells.v[r].label;
        if (!(area[l] > 0)) continue;
        t->v[c].v[r] = 1; t->v[c + 1].v[r] = area[l]; t->v[c + 2].v[r] = mean[l];
    }
}

static CellTable channel_table(const Prepared *p, Table spots, Table dense) {
    CellTable t = { .rows = p->rows };
    int *row_of = NEW(int, (size_t)p->top + 1);
    Tally *cell = NEW(Tally, (size_t)p->top + 1), *bud = NEW(Tally, (size_t)p->top + 1);
    for (int r = 0; r < p->rows; r++) row_of[p->cells.v[r].label] = r;
    tally_spots(p->mask, p->nucleus, p->h, p->w, spots, dense, p->known, p->top, cell);
    tally_nuclei(p->mask, p->nucleus, p->h, p->w, p->known, p->top, cell);
    int id = add_col(&t, "image_cell_id", false);
    for (int r = 0; r < p->rows; r++) t.v[id].v[r] = p->cells.v[r].label;
    shape_columns(&t, p->cells, row_of, "", false);
    if (p->bud) shape_columns(&t, p->buds, row_of, "_bud", p->buds.n < p->rows);
    static const char *const names[] = { "nuclei", "spots", "dense_regions", "decomposed_RNAs", "tx", "nascent_RNAs", "total_RNAs" };
    int c = t.n;
    for (int k = 0; k < COUNT(names); k++) add_col(&t, names[k], false);
    for (int r = 0; r < p->rows; r++) {
        const Tally *a = &cell[p->cells.v[r].label];
        double v[] = { (double)a->nuclei, (double)a->spots, (double)a->dense_regions, (double)a->decomposed, (double)a->tx, (double)a->nascent,
                       (double)(a->spots + a->decomposed - a->dense_regions) };
        for (int k = 0; k < COUNT(names); k++) t.v[c + k].v[r] = v[k];
    }
    if (p->bud) {
        static const char *const bud_names[] = { "spots_bud", "dense_regions_bud", "decomposed_RNAs_bud", "tx_bud", "nascent_RNAs_bud", "nuclei_bud", "total_RNAs_bud" };
        tally_spots(p->bud, p->nucleus, p->h, p->w, spots, dense, p->known, p->top, bud);
        tally_nuclei(p->bud, p->nucleus, p->h, p->w, p->known, p->top, bud);
        c = t.n;
        for (int k = 0; k < COUNT(bud_names); k++) add_col(&t, bud_names[k], false);
        for (int r = 0; r < p->rows; r++) {
            const Tally *a = &bud[p->cells.v[r].label];
            double v[] = { (double)a->spots, (double)a->dense_regions, (double)a->decomposed, (double)a->tx, (double)a->nascent, (double)a->nuclei,
                           (double)(a->spots + a->decomposed - a->dense_regions) };
            for (int k = 0; k < COUNT(bud_names); k++) t.v[c + k].v[r] = v[k];
        }
    }
    nucleus_columns(&t, p, p->mother_area, p->mother_mean, "mother_nuclei_count", "mother_nuclei_area", "mother_nuclei_mean_intensity");
    if (p->bud) {
        nucleus_columns(&t, p, p->bud_area, p->bud_mean, "nuclei_bud_count", "nuclei_bud_area", "nuclei_bud_mean_intensity");
        int a = add_col(&t, "spots_mother", false), b = add_col(&t, "total_RNAs_mother", false);
        for (int r = 0; r < p->rows; r++) {
            const Tally *x = &cell[p->cells.v[r].label], *y = &bud[p->cells.v[r].label];
            t.v[a].v[r] = (double)(x->spots - y->spots);
            t.v[b].v[r] = (double)((x->spots + x->decomposed - x->dense_regions) - (y->spots + y->decomposed - y->dense_regions));
        }
    }
    mem_free(row_of); mem_free(cell); mem_free(bud);
    return t;
}

CellTable spot_assignment(Arr cell_masks, const Arr *bud_labels, Arr nucleus_labels, Arr dapi, Table spots, Table dense) {
    Prepared p = prepare(cell_masks, bud_labels, nucleus_labels, dapi);
    CellTable t = channel_table(&p, spots, dense);
    prepared_free(&p);
    return t;
}

/* ================================================================================================= flags */
static const char LATE_M[] = "late-M pair?", HIGH_ASH[] = "high ASH1/CLB2, no bud";

static int by_value(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
/* the median as pandas gives it: without NaN, the mean of the two middle values; NAN when there is nothing */
static double median_of(const double *v, const u8 *use, int n) {
    double *s = NEW(double, (size_t)n + 1), m = NAN;
    int k = 0;
    for (int i = 0; i < n; i++) if (use[i] && !isnan(v[i])) s[k++] = v[i];
    qsort(s, (size_t)k, sizeof(double), by_value);
    if (k) m = k % 2 ? s[k / 2] : (s[k / 2 - 1] + s[k / 2]) / 2.;
    mem_free(s);
    return m;
}
/* a column as floats, or zeros when the table does not have it (_col of the Python modules) */
static double *col_or_zero(const CellTable *t, const char *name) {
    double *v = NEW(double, (size_t)t->rows + 1);
    int c = cell_col(t, name);
    if (c >= 0) memcpy(v, t->v[c].v, sizeof(double) * (size_t)t->rows);
    return v;
}
typedef struct { i64 id; int row; } IdRow;
static int by_id(const void *a, const void *b) { const IdRow *x = a, *y = b; return x->id != y->id ? (x->id > y->id) - (x->id < y->id) : (x->row > y->row) - (x->row < y->row); }
typedef struct { IdRow *v; int n; } Index;
/* the rows of the cells (image_cell_id > 0), to be found by their id */
static Index index_of(const CellTable *t) {
    const double *id = need_col(t, "image_cell_id");
    Index x = { NEW(IdRow, (size_t)t->rows + 1), 0 };
    for (int r = 0; r < t->rows; r++) if (id[r] > 0) x.v[x.n++] = (IdRow){ (i64)id[r], r };
    qsort(x.v, (size_t)x.n, sizeof(IdRow), by_id);
    return x;
}
static int row_with(const Index *x, i64 id) {                 /* -1 when the table has no such cell */
    int a = 0, b = x->n;
    while (a < b) { int m = (a + b) / 2; if (x->v[m].id < id) a = m + 1; else b = m; }
    return a < x->n && x->v[a].id == id ? x->v[a].row : -1;
}

typedef struct { i32 *v; int n, cap; } Labels;
static int by_label(const void *a, const void *b) { i32 x = *(const i32 *)a, y = *(const i32 *)b; return (x > y) - (x < y); }
/* the other labels within gap pixels (steps up, down, left, right) of cell g, in increasing order */
static Labels neighbours(const i32 *m, int H, int W, const Region *box, i32 g, int gap, u8 *seen) {
    Labels out = {0};
    int y0 = MAX(box->y0 - gap - 1, 0), x0 = MAX(box->x0 - gap - 1, 0), y1 = MIN(box->y1 + gap + 1, H), x1 = MIN(box->x1 + gap + 1, W);
    if (y1 <= y0 || x1 <= x0) return out;
    int h = y1 - y0, w = x1 - x0;
    size_t n = (size_t)h * (size_t)w;
    i32 *dist = NEW_RAW(i32, n + 1), *queue = NEW_RAW(i32, n + 1);
    size_t head = 0, tail = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        dist[i] = m[(size_t)(y + y0) * (size_t)W + (size_t)(x + x0)] == g ? 0 : -1;
        if (!dist[i]) queue[tail++] = (i32)i;
    }
    while (head < tail) {
        i32 i = queue[head++];
        int y = i / w, x = i % w;
        if (gap >= 1 && dist[i] >= gap) continue;             /* gap 0: SciPy then grows until nothing changes */
        static const int dy[4] = {-1, 1, 0, 0}, dx[4] = {0, 0, -1, 1};
        for (int k = 0; k < 4; k++) {
            int yy = y + dy[k], xx = x + dx[k];
            if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
            size_t q = (size_t)yy * (size_t)w + (size_t)xx;
            if (dist[q] >= 0) continue;
            dist[q] = dist[i] + 1;
            queue[tail++] = (i32)q;
            i32 l = m[(size_t)(yy + y0) * (size_t)W + (size_t)(xx + x0)];
            if (l > 0 && l != g && !seen[l]) { seen[l] = 1; PUSH(out, l); }
        }
    }
    for (int i = 0; i < out.n; i++) seen[out.v[i]] = 0;
    if (out.n) qsort(out.v, (size_t)out.n, sizeof(i32), by_label);
    mem_free(dist); mem_free(queue);
    return out;
}

typedef struct { int row; double ash; } High;
static int by_ash(const void *a, const void *b) {             /* most ASH1/CLB2 first; equal: in the order of the table */
    const High *x = a, *y = b;
    return x->ash != y->ash ? (y->ash > x->ash) - (y->ash < x->ash) : (x->row > y->row) - (x->row < y->row);
}

CellFlags compute_flags(const CellTable *t, Arr masks, FlagSettings s) {
    CellFlags out = {0};
    int H = masks.h, W = masks.w, n = t->rows, gap = s.max_gap_px;
    i32 *m = labels_of(masks, H, W, "cell masks");
    const double *id = need_col(t, "image_cell_id"), *b0 = need_col(t, "bbox-0"), *b1 = need_col(t, "bbox-1"), *b2 = need_col(t, "bbox-2"),
                 *b3 = need_col(t, "bbox-3"), *ash = need_col(t, "total_RNAs");
    double *bud_area = col_or_zero(t, "area_bud"), *n_area = col_or_zero(t, "mother_nuclei_area"), *n_int = col_or_zero(t, "mother_nuclei_mean_intensity");
    double *dna = NEW(double, (size_t)n + 1);
    u8 *cell = NEW(u8, (size_t)n + 1), *unbudded = NEW(u8, (size_t)n + 1), *edge = NEW(u8, (size_t)n + 1), *ref = NEW(u8, (size_t)n + 1),
       *has_nuc = NEW(u8, (size_t)n + 1), *own_nuc = NEW(u8, (size_t)n + 1), *used = NEW(u8, (size_t)n + 1);
    bool any_ref = false, any_nuc = false;
    for (int r = 0; r < n; r++) {
        cell[r] = id[r] > 0;
        unbudded[r] = bud_area[r] <= 0;
        edge[r] = b0[r] <= 0 || b1[r] <= 0 || b2[r] >= H || b3[r] >= W;
        ref[r] = cell[r] && unbudded[r] && !edge[r];          /* the typical unbudded cell is the median of these */
        has_nuc[r] = ref[r] && n_area[r] > 30;
        dna[r] = n_area[r] * n_int[r];
        any_ref |= ref[r]; any_nuc |= has_nuc[r];
    }
    double ash_ref = any_ref ? median_of(ash, ref, n) : 1.0;
    if (!(ash_ref >= 1.0)) ash_ref = 1.0;                     /* max(median, 1.0) */
    double ref_area = any_nuc ? median_of(n_area, has_nuc, n) : NAN, ref_int = any_nuc ? median_of(n_int, has_nuc, n) : NAN,
           ref_dna = any_nuc ? median_of(dna, has_nuc, n) : NAN;
    for (int r = 0; r < n; r++) own_nuc[r] = n_area[r] >= s.nucleus_area * ref_area && n_int[r] >= s.nucleus_intensity * ref_int;
#define DNA_REL(r) (ref_dna > 0 ? dna[r] / ref_dna : NAN)
    /* the bounding box of every label in the masks, and where it is in the table */
    size_t count = (size_t)H * (size_t)W;
    i32 top = max_label(m, count);
    Region *box = NEW(Region, (size_t)top + 1);
    u8 *seen = NEW(u8, (size_t)top + 1);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        i32 l = m[(size_t)y * (size_t)W + (size_t)x];
        if (l <= 0) continue;
        Region *r = &box[l];
        if (!r->label) { r->label = l; r->y0 = y; r->x0 = x; r->x1 = x + 1; }
        r->y1 = y + 1;
        if (x < r->x0) r->x0 = x;
        if (x >= r->x1) r->x1 = x + 1;
    }
    Index index = index_of(t);
    /* every unbudded cell with much ASH1/CLB2 is flagged once, the highest first */
    struct { High *v; int n, cap; } high = {0};
    for (int r = 0; r < n; r++) if (ref[r] && ash[r] / ash_ref >= s.fold) { High x = { r, ash[r] }; PUSH(high, x); }
    if (high.n) qsort(high.v, (size_t)high.n, sizeof(High), by_ash);
    for (int k = 0; k < high.n; k++) {
        int g = high.v[k].row, partner = -1;
        if (used[g]) continue;
        /* late-M pair: the cell and an unbudded neighbour have each their own nucleus */
        if (own_nuc[g] && id[g] <= top && box[(i32)id[g]].label) {
            Labels near = neighbours(m, H, W, &box[(i32)id[g]], (i32)id[g], gap, seen);
            for (int i = 0; i < near.n; i++) {
                int r = row_with(&index, near.v[i]);
                if (r < 0 || used[r] || !unbudded[r] || edge[r] || !own_nuc[r]) continue;
                if (partner < 0 || ash[r] > ash[partner]) partner = r;
            }
            mem_free(near.v);
        }
        CellFlag f = { .label = (i64)id[g], .dna_rel = py_round(DNA_REL(g), 2) };
        Buf why = {0};
        if (partner >= 0) {
            int h = partner;
            f.flag = LATE_M;
            f.y0 = (int)MIN(b0[g], b0[h]); f.x0 = (int)MIN(b1[g], b1[h]); f.y1 = (int)MAX(b2[g], b2[h]); f.x1 = (int)MAX(b3[g], b3[h]);
            f.ash_rel = py_round((ash[g] + ash[h]) / ash_ref, 1);
            buf_str(&why, "cells "); add_int(&why, (i64)id[g]); buf_str(&why, " and "); add_int(&why, (i64)id[h]);
            buf_str(&why, ": each with its own nucleus, ASH1/CLB2 "); add_fixed(&why, ash[g], 0); buf_str(&why, " + "); add_fixed(&why, ash[h], 0);
            buf_str(&why, " molecules (typical unbudded cell "); add_fixed(&why, ash_ref, 0);
            buf_str(&why, ") - mother + daughter in late M, or just divided? Pair them if they belong together.");
            used[g] = used[h] = 1;
        } else {
            f.flag = HIGH_ASH;
            f.y0 = (int)b0[g]; f.x0 = (int)b1[g]; f.y1 = (int)b2[g]; f.x1 = (int)b3[g];
            f.ash_rel = py_round(ash[g] / ash_ref, 1);
            buf_str(&why, "ASH1/CLB2 "); add_fixed(&why, ash[g] / ash_ref, 0); buf_str(&why, "x a typical unbudded cell ("); add_fixed(&why, ash[g], 0);
            buf_str(&why, " molecules), no bud: a newborn daughter, or a small bud that is not marked?");
            if (isfinite(DNA_REL(g))) {
                buf_str(&why, " DAPI signal "); add_fixed(&why, DNA_REL(g), 1);
                buf_str(&why, "x a typical unbudded cell (rough DNA-content hint: ~1 = G1-like, higher = S/G2-like).");
            }
            used[g] = 1;
        }
        f.reason = why.v;
        PUSH(out, f);
    }
#undef DNA_REL
    mem_free(m); mem_free(bud_area); mem_free(n_area); mem_free(n_int); mem_free(dna); mem_free(cell); mem_free(unbudded); mem_free(edge);
    mem_free(ref); mem_free(has_nuc); mem_free(own_nuc); mem_free(used); mem_free(box); mem_free(seen); mem_free(index.v); mem_free(high.v);
    return out;
}
char *cell_flags_csv(const CellFlags *f) {
    Buf b = {0};
    buf_str(&b, "label,flag,reason,y0,x0,y1,x1,ash_rel,dna_rel" LINE_END);
    for (int i = 0; i < f->n; i++) {
        const CellFlag *r = &f->v[i];
        add_number(&b, (double)r->label, false, true);
        csv_field(&b, r->flag, false); csv_field(&b, r->reason, false);
        add_number(&b, r->y0, false, false); add_number(&b, r->x0, false, false); add_number(&b, r->y1, false, false); add_number(&b, r->x1, false, false);
        add_number(&b, r->ash_rel, true, false); add_number(&b, r->dna_rel, true, false);
        buf_str(&b, LINE_END);
    }
    return b.v;
}
void cell_flags_free(CellFlags *f) {
    for (int i = 0; i < f->n; i++) mem_free(f->v[i].reason);
    mem_free(f->v);
    memset(f, 0, sizeof *f);
}

/* ================================================================================================= cell-cycle phases */
static const char *const PHASE_ORDER[] = { "G1", "S", "G2", "M", "unbudded", "NA", "not assessed" };
enum { P_G1, P_S, P_G2, P_M, P_UNBUDDED, P_NA, P_NOT_ASSESSED };

CellPhases assign_phases(const CellTable *t, CycleSettings s, double pixel_um, const CellTable *ash_table) {
    CellPhases out = {0};
    const double *id = need_col(t, "image_cell_id");
    double *bud = col_or_zero(t, "area_bud"), *length = col_or_zero(t, "axis_major_length"), *n_mother = col_or_zero(t, "mother_nuclei_count"),
           *n_bud = col_or_zero(t, "nuclei_bud_count");
    Index ash_index = {0};
    const double *ash_all = NULL;
    if (ash_table) { ash_index = index_of(ash_table); ash_all = need_col(ash_table, "total_RNAs"); }
    double area_um2 = power(pixel_um, 2.);
    for (int r = 0; r < t->rows; r++) {
        if (!(id[r] > 0)) continue;
        double b = bud[r] * area_um2, len = length[r] * pixel_um, nb = n_bud[r], ash = NAN;
        if (ash_table) { int a = row_with(&ash_index, (i64)id[r]); if (a >= 0) ash = ash_all[a]; }
        int p;
        Buf w = {0};
        if (!(s.min_length_um < len && len < s.max_length_um)) { p = P_NOT_ASSESSED; buf_str(&w, "cell length "); add_fixed(&w, len, 1); buf_str(&w, " \xC2\xB5m"); }
        else if (n_mother[r] != 1) { p = P_NOT_ASSESSED; add_fixed(&w, n_mother[r], 0); buf_str(&w, " nuclei in the mother"); }
        else if (b <= 0) {
            if (!ash_table) { p = P_UNBUDDED; buf_str(&w, "no bud (no ASH1/CLB2 channel to tell G1 apart)"); }
            else if (ash <= s.g1_max_ash) { p = P_G1; buf_str(&w, "no bud, "); add_fixed(&w, ash, 0); buf_str(&w, " ASH1/CLB2 mRNAs"); }
            else { p = P_NA; buf_str(&w, "no bud but "); add_fixed(&w, ash, 0); buf_str(&w, " ASH1/CLB2 mRNAs (newborn daughter, or an unmarked bud?)"); }
        } else if (nb == 0) {
            buf_str(&w, "bud "); add_fixed(&w, b, 1);
            if (b < s.s_g2_bud_um2) { p = P_S; buf_str(&w, " \xC2\xB5m\xC2\xB2, no nucleus"); }
            else if (b < s.max_bud_um2) { p = P_G2; buf_str(&w, " \xC2\xB5m\xC2\xB2, no nucleus"); }
            else {
                char g[64];
                snprintf(g, sizeof g, "%g", s.max_bud_um2);
                p = P_NA; buf_str(&w, " \xC2\xB5m\xC2\xB2 without a nucleus (larger than "); buf_str(&w, g); buf_str(&w, " \xC2\xB5m\xC2\xB2)");
            }
        } else if (nb == 1) {
            if (b >= s.s_g2_bud_um2) { p = P_M; buf_str(&w, "bud "); add_fixed(&w, b, 1); buf_str(&w, " \xC2\xB5m\xC2\xB2 with a nucleus"); }
            else { p = P_NA; buf_str(&w, "nucleus in a small bud ("); add_fixed(&w, b, 1); buf_str(&w, " \xC2\xB5m\xC2\xB2)"); }
        } else { p = P_NA; add_fixed(&w, nb, 0); buf_str(&w, " nuclei in the bud"); }
        /* Series.round(2) of NumPy: times 100, to the nearest whole number (half to even), divided by 100 */
        CellPhase c = { (i64)id[r], PHASE_ORDER[p], w.v, rint(b * 100.) / 100., rint(len * 100.) / 100., (i64)n_mother[r], (i64)nb, ash };
        PUSH(out, c);
    }
    mem_free(bud); mem_free(length); mem_free(n_mother); mem_free(n_bud); mem_free(ash_index.v);
    return out;
}
Json *phase_counts(const CellPhases *p) {
    Json *counts = json_dict();
    for (int k = 0; k < COUNT(PHASE_ORDER); k++) {
        int n = 0;
        for (int i = 0; i < p->n; i++) n += p->v[i].phase == PHASE_ORDER[k];
        if (n) json_set(counts, PHASE_ORDER[k], json_int(n));
    }
    return counts;
}
char *cell_phases_csv(const CellPhases *p) {
    Buf b = {0};
    buf_str(&b, "image_cell_id,cell_cycle_phase,why,bud_area_um2,cell_length_um,mother_nuclei_count,nuclei_bud_count,ash_RNAs" LINE_END);
    for (int i = 0; i < p->n; i++) {
        const CellPhase *r = &p->v[i];
        add_number(&b, (double)r->id, false, true);
        csv_field(&b, r->phase, false); csv_field(&b, r->why, false);
        add_number(&b, r->bud_area_um2, true, false); add_number(&b, r->cell_length_um, true, false);
        add_number(&b, (double)r->mother_nuclei_count, false, false); add_number(&b, (double)r->nuclei_bud_count, false, false);
        add_number(&b, r->ash_rnas, true, false);
        buf_str(&b, LINE_END);
    }
    return b.v;
}
void cell_phases_free(CellPhases *p) {
    for (int i = 0; i < p->n; i++) mem_free(p->v[i].why);
    mem_free(p->v);
    memset(p, 0, sizeof *p);
}

/* ================================================================================================= the files of an image folder */
static char *in_folder(const char *folder, const char *name) { return path_join(folder, name); }
static char *counts_file(const char *folder, const char *channel) {
    char *name = str_fmt("%s.csv", channel), *path = path_join(folder, name);
    mem_free(name);
    return path;
}
static Arr read_mask(const char *folder, const char *name, const char *made_by, bool optional) {
    char *path = in_folder(folder, name);
    Arr a = {0};
    if (file_exists(path)) a = tiff_read(path);
    else if (!optional) fail("%s is missing: it is written by %s - run that step for this image first", path, made_by);
    mem_free(path);
    return a;
}
static Table read_table(const char *folder, const char *channel, const char *suffix) {
    char *name = str_fmt("%s%s", channel, suffix), *path = path_join(folder, name);
    if (!file_exists(path)) fail("%s is missing: it is written by step 3 (spots) - run that step for this image first", path);
    Table t = npy_read(path);
    mem_free(name); mem_free(path);
    return t;
}
/* Python's "is this value true": false, null, 0, "" and empty lists count as no */
static bool truthy(const Json *j) {
    if (!j) return false;
    switch (j->type) {
    case J_NULL: return false;
    case J_BOOL: return j->b;
    case J_NUM: return j->num != 0;
    case J_STR: return j->str && *j->str;
    default: return j->n > 0;
    }
}
/* one setting of a config block, or buddy's default (config.py) when the block or the key is not there */
static Json *setting(const Json *block, const char *key) {
    static const struct { const char *key, *value; } defaults[] = {
        { "fold", "8" }, { "nucleus_area", "0.5" }, { "nucleus_intensity", "0.7" }, { "max_gap_px", "10" },
        { "g1_max_ash", "5" }, { "s_g2_bud_um2", "2.0" }, { "max_bud_um2", "15.0" }, { "min_length_um", "2.0" }, { "max_length_um", "20.0" },
        { "enabled", "true" }, { "ash_channel", "null" } };
    Json *v = json_get(block, key);
    if (v) return json_copy(v);
    for (int i = 0; i < COUNT(defaults); i++) if (str_eq(defaults[i].key, key)) return json_parse(defaults[i].value, "built-in settings");
    return json_null();
}
static double setting_num(const Json *block, const char *key) {
    Json *v = setting(block, key);
    if (v->type != J_NUM && v->type != J_BOOL) fail("config: \"%s\" must be a number", key);
    return v->type == J_BOOL ? v->b : v->num;
}
/* settings["ash_channel"] or bud_classification["ash_channel"] */
static const char *ash_channel_of(const Json *block, const Json *bud) {
    const Json *own = json_get(block, "ash_channel"), *other = json_get(bud, "ash_channel");
    if (truthy(own) && own->type == J_STR) return own->str;
    if (!bud || !other) return "ASH1CLB2";                     /* the default of "bud_classification" */
    return other->type == J_STR ? other->str : "None";
}
static bool is_dapi(const char *channel) { return str_eq(channel, "DAPI"); }

void count_spots_files(const char *folder, StrList channels) {
    log_line("assign spots");
    Arr cells = read_mask(folder, "corrected/DIC_corrected_masks.tif", "step 3 (spots, alignment) or step 4 (napari)", false);   /* read again: may have been corrected by hand */
    Arr nuclei = read_mask(folder, "corrected/DAPI_corrected_masks.tif", "step 3 (spots) or step 4 (napari)", false);
    Arr buds = read_mask(folder, "corrected/bud_corrected_masks.tif", "", true);                          /* step 3b or 4 may not have made buds yet */
    if (cells.d != 1) fail("corrected/DIC_corrected_masks.tif must be one 2D image");
    if (nuclei.d != 1 || nuclei.h != cells.h || nuclei.w != cells.w) fail("corrected/DAPI_corrected_masks.tif and corrected/DIC_corrected_masks.tif differ in size");
    if (buds.p && (buds.d != 1 || buds.h != cells.h || buds.w != cells.w)) fail("corrected/bud_corrected_masks.tif and corrected/DIC_corrected_masks.tif differ in size");
    size_t n = arr_count(cells);
    Arr cell_labels = arr_to(cells, I32), bud_labels = arr_new(I32, 1, cells.h, cells.w), nucleus_labels = arr_new(I32, 1, cells.h, cells.w);
    i32 *c = cell_labels.p, *b = bud_labels.p, *nu = nucleus_labels.p;
    for (size_t i = 0; i < n; i++) {
        if (buds.p) b[i] = arr_get(buds, i) == 1 ? c[i] : 0;                       /* 1 = bud, 2 = background, 3 = mother */
        nu[i] = arr_get(nuclei, i) > 0 ? c[i] : 0;
    }
    if (!buds.p) log_line("..no corrected/bud_corrected_masks.tif: counting without bud compartment");
    char *dapi_file = in_folder(folder, "DAPI.tif");
    if (!file_exists(dapi_file)) fail("%s is missing: it is written by step 1 (read) - run that step for this image first", dapi_file);
    Arr dapi = tiff_read_max(dapi_file);
    /* all tables are read before anything is written: a missing one stops the step, as in Python */
    Table *spot_tables = NEW(Table, (size_t)channels.n + 1), *dense_tables = NEW(Table, (size_t)channels.n + 1);
    for (int k = 0; k < channels.n; k++) if (!is_dapi(channels.v[k])) spot_tables[k] = read_table(folder, channels.v[k], "_spots.npy");
    for (int k = 0; k < channels.n; k++) if (!is_dapi(channels.v[k])) dense_tables[k] = read_table(folder, channels.v[k], "_dense_regions.npy");
    Prepared p = prepare(cell_labels, buds.p ? &bud_labels : NULL, nucleus_labels, dapi);
    for (int k = 0; k < channels.n; k++) {
        const char *ch = channels.v[k];
        if (is_dapi(ch)) continue;
        Table spots = spot_tables[k], dense = dense_tables[k];
        CellTable t = channel_table(&p, spots, dense);
        char *text = cell_table_csv(&t), *path = counts_file(folder, ch);
        quant_write_text(path, text);
        log_line("..channel %s: saving results to %s", ch, path);
        mem_free(text); mem_free(path); mem_free(spots.v); mem_free(dense.v);
        cell_table_free(&t);
    }
    prepared_free(&p);
    mem_free(dapi_file); mem_free(spot_tables); mem_free(dense_tables);
    arr_free(&cells); arr_free(&nuclei); arr_free(&buds); arr_free(&cell_labels); arr_free(&bud_labels); arr_free(&nucleus_labels); arr_free(&dapi);
}

Json *flag_cells_files(const char *folder, const Json *settings, const Json *bud) {
    Json *enabled = setting(settings, "enabled");
    if (!truthy(enabled)) return NULL;
    const char *ch = ash_channel_of(settings, bud);
    char *counts = counts_file(folder, ch), *masks_file = in_folder(folder, "corrected/DIC_corrected_masks.tif"), *out = in_folder(folder, "cell_flags.csv");
    if (!file_exists(counts) || !file_exists(masks_file)) {
        log_line("..no %s channel counts - no cell flags", ch);
        if (file_exists(out)) file_delete(out);
        mem_free(counts); mem_free(masks_file); mem_free(out);
        return NULL;
    }
    FlagSettings s = { setting_num(settings, "fold"), setting_num(settings, "nucleus_area"), setting_num(settings, "nucleus_intensity"),
                       (int)setting_num(settings, "max_gap_px") };
    CellTable cells = cell_table_read(counts);
    Arr masks = tiff_read(masks_file);
    if (masks.d != 1) fail("corrected/DIC_corrected_masks.tif must be one 2D image");
    CellFlags flags = compute_flags(&cells, masks, s);
    char *text = cell_flags_csv(&flags);
    quant_write_text(out, text);
    Json *result = json_dict();
    json_set(result, "ash_channel", json_str(ch));
    json_set(result, "n_flags", json_int(flags.n));
    static const char *const keys[] = { "fold", "nucleus_area", "nucleus_intensity", "max_gap_px" };
    for (int i = 0; i < COUNT(keys); i++) json_set(result, keys[i], setting(settings, keys[i]));
    log_line("..%d cells flagged for high %s (cell_flags.csv)", flags.n, ch);
    mem_free(text); mem_free(counts); mem_free(masks_file); mem_free(out);
    cell_table_free(&cells); cell_flags_free(&flags); arr_free(&masks);
    return result;
}

Json *assign_cell_cycle_files(const char *folder, StrList channels, const Json *settings, const Json *bud, double scale_yx_nm) {
    char *out = in_folder(folder, "cell_cycle.csv");
    const char *first = NULL;                                 /* the first channel that has counts */
    for (int k = 0; k < channels.n && !first; k++) {
        if (is_dapi(channels.v[k])) continue;
        char *counts = counts_file(folder, channels.v[k]);
        if (file_exists(counts)) first = channels.v[k];
        mem_free(counts);
    }
    Json *enabled = setting(settings, "enabled");
    if (!truthy(enabled) || !first) {
        if (file_exists(out)) file_delete(out);
        mem_free(out);
        return NULL;
    }
    const char *ash_channel = ash_channel_of(settings, bud);
    char *ash_file = counts_file(folder, ash_channel), *first_file = counts_file(folder, first);
    bool with_ash = file_exists(ash_file);
    if (!with_ash) log_line("..no %s counts: unbudded cells are called 'unbudded', not G1", ash_channel);
    CellTable table = cell_table_read(with_ash ? ash_file : first_file);
    CycleSettings s = { setting_num(settings, "g1_max_ash"), setting_num(settings, "s_g2_bud_um2"), setting_num(settings, "max_bud_um2"),
                        setting_num(settings, "min_length_um"), setting_num(settings, "max_length_um") };
    CellPhases phases = assign_phases(&table, s, scale_yx_nm / 1000, with_ash ? &table : NULL);
    char *text = cell_phases_csv(&phases);
    quant_write_text(out, text);
    Json *result = json_dict(), *counts = phase_counts(&phases);
    json_set(result, "ash_channel", with_ash ? json_str(ash_channel) : json_null());
    json_set(result, "counts", counts);
    static const char *const keys[] = { "g1_max_ash", "s_g2_bud_um2", "max_bud_um2", "min_length_um", "max_length_um" };
    for (int i = 0; i < COUNT(keys); i++) json_set(result, keys[i], setting(settings, keys[i]));
    Buf line = {0};
    for (int i = 0; i < counts->n; i++) buf_fmt(&line, "%s%s %d", i ? ", " : "", counts->keys[i], (int)counts->v[i]->num);
    log_line("..cell-cycle phases (cell_cycle.csv): %s", line.v ? line.v : "");
    mem_free(line.v); mem_free(text); mem_free(out); mem_free(ash_file); mem_free(first_file);
    cell_table_free(&table); cell_phases_free(&phases);
    return result;
}

void count_step(const char *folder, const Json *config, StrList channels, QuantResults *results) {
    const Json *bud = json_get(config, "bud_classification"), *scale = json_get(json_get(config, "spots"), "scale");
    if (!scale || scale->type != J_LIST) scale = json_get(json_get(config, "parameters"), "scale");
    if (!scale || scale->type != J_LIST || scale->n < 2 || scale->v[1]->type != J_NUM) fail("config \"spots\": \"scale\" must be set (voxel size in z, y, x)");
    QuantResults r = {0};
    count_spots_files(folder, channels);
    r.cell_flags = flag_cells_files(folder, json_get(config, "cell_flags"), bud);
    r.cell_cycle = assign_cell_cycle_files(folder, channels, json_get(config, "cell_cycle"), bud, scale->v[1]->num);
    if (results) *results = r;
}
