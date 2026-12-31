/* trend.c - the smooth line through a cloud of dots, with its 95 % band, as in the paper: a generalized additive model with
   one smooth, y ~ s(x, bs = "cs"), REML, as ggplot's geom_smooth(method = "gam") asks mgcv for it. Written after S. N. Wood,
   Generalized Additive Models (2nd ed., 2017): a cubic regression spline with 10 knots (5.3.1), shrinkage (5.4.3), REML (6.2.6). */
#include <math.h>
#include <stdlib.h>
#include "trend.h"

enum { K = 10 };
typedef double Mat[K][K];

static int by_double(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
/* a = L L'; false when it is not positive definite. ldet: the logarithm of the determinant */
static bool cholesky(Mat a, int n, double *ldet) {
    *ldet = 0;
    for (int j = 0; j < n; j++) {
        double d = a[j][j];
        for (int k = 0; k < j; k++) d -= a[j][k] * a[j][k];
        if (!(d > 0)) return false;
        a[j][j] = sqrt(d);
        *ldet += log(d);
        for (int i = j + 1; i < n; i++) {
            double s = a[i][j];
            for (int k = 0; k < j; k++) s -= a[i][k] * a[j][k];
            a[i][j] = s / a[j][j];
        }
    }
    return true;
}
static void forward(Mat l, int n, double *b) { for (int i = 0; i < n; i++) { for (int k = 0; k < i; k++) b[i] -= l[i][k] * b[k]; b[i] /= l[i][i]; } }
static void backward(Mat l, int n, double *b) { for (int i = n; i-- > 0;) { for (int k = i + 1; k < n; k++) b[i] -= l[k][i] * b[k]; b[i] /= l[i][i]; } }
/* the eigenvalues (on the diagonal of a afterwards) and eigenvectors (columns of v) of a symmetric matrix: Jacobi's rotations */
static void eigen(Mat a, Mat v, int n) {
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) v[i][j] = i == j;
    for (int round = 0; round < 60; round++) {
        double off = 0, on = 0;
        for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) *(i == j ? &on : &off) += a[i][j] * a[i][j];
        if (off <= 1e-28 * on) return;
        for (int p = 0; p < n; p++) for (int q = p + 1; q < n; q++) {
            if (a[p][q] == 0) continue;
            double z = (a[q][q] - a[p][p]) / (2 * a[p][q]), t = (z >= 0 ? 1 : -1) / (fabs(z) + sqrt(z * z + 1)), c = 1 / sqrt(t * t + 1), s = t * c;
            for (int k = 0; k < n; k++) { double x = a[k][p], y = a[k][q]; a[k][p] = c * x - s * y; a[k][q] = s * x + c * y; }
            for (int k = 0; k < n; k++) { double x = a[p][k], y = a[q][k]; a[p][k] = c * x - s * y; a[q][k] = s * x + c * y; }
            for (int k = 0; k < n; k++) { double x = v[k][p], y = v[k][q]; v[k][p] = c * x - s * y; v[k][q] = s * x + c * y; }
        }
    }
}

typedef struct { double knot[K], F[K][K]; } Spline;            /* F: from the values at the knots to the second derivatives there */
static void spline_row(const Spline *s, double x, double *row) {
    int j = 0;
    while (j < K - 2 && x > s->knot[j + 1]) j++;
    double h = s->knot[j + 1] - s->knot[j], a = s->knot[j + 1] - x, b = x - s->knot[j];
    double c = (a * a * a / h - h * a) / 6, d = (b * b * b / h - h * b) / 6;
    for (int i = 0; i < K; i++) row[i] = c * s->F[j][i] + d * s->F[j + 1][i];
    row[j] += a / h; row[j + 1] += b / h;
}

typedef struct { Mat xx, pen; double xy[K], yy, n; } Model;
/* minus twice the restricted likelihood at this smoothness, without its constants; fills the solution */
static double reml(const Model *m, double lambda, Mat chol, double *beta, double *scale) {
    double ldet, energy = m->yy;
    for (int i = 0; i < K; i++) for (int j = 0; j < K; j++) chol[i][j] = m->xx[i][j] + lambda * m->pen[i][j];
    if (!cholesky(chol, K, &ldet)) return INFINITY;
    for (int i = 0; i < K; i++) beta[i] = m->xy[i];
    forward(chol, K, beta); backward(chol, K, beta);
    for (int i = 0; i < K; i++) energy -= beta[i] * m->xy[i];   /* the squares that are left, with the penalty */
    energy = MAX(energy, 1e-12 * MAX(m->yy, 1e-300));
    *scale = energy / (m->n - 1);
    return (m->n - 1) * log(energy) + ldet - (K - 1) * log(lambda);
}

bool trend_fit(const double *x, const double *y, int n, Trend *t) {
    double *u = NEW(double, n + 1);
    int distinct = 0;
    for (int i = 0; i < n; i++) u[i] = x[i];
    qsort(u, (size_t)n, sizeof *u, by_double);
    for (int i = 0; i < n; i++) if (!i || u[i] != u[distinct - 1]) u[distinct++] = u[i];
    if (distinct < K || n < K + 2) { mem_free(u); return false; }        /* mgcv refuses these too */
    Spline s;
    for (int k = 0; k < K; k++) {
        double at = (distinct - 1) * (double)k / (K - 1);
        int low = MIN((int)floor(at + 1e-12), distinct - 2);
        s.knot[k] = u[low] + (at - low) * (u[low + 1] - u[low]);
    }
    double from = u[0], to = u[distinct - 1];
    mem_free(u);
    /* the penalty: S = D' B^-1 D, and F = B^-1 D */
    double D[K][K] = {{0}}, unit = (to - from) / (K - 1), ldet;
    Mat B = {{0}}, S = {{0}}, V;
    for (int i = 0; i < K; i++) s.knot[i] = (s.knot[i] - from) / unit;   /* knots of order 1 apart: no huge or tiny numbers */
    for (int i = 0; i < K - 2; i++) {
        double h0 = s.knot[i + 1] - s.knot[i], h1 = s.knot[i + 2] - s.knot[i + 1];
        D[i][i] = 1 / h0; D[i][i + 1] = -1 / h0 - 1 / h1; D[i][i + 2] = 1 / h1;
        B[i][i] = (h0 + h1) / 3;
        if (i + 1 < K - 2) B[i][i + 1] = B[i + 1][i] = h1 / 6;
    }
    if (!cholesky(B, K - 2, &ldet)) return false;
    memset(s.F, 0, sizeof s.F);
    for (int j = 0; j < K; j++) {
        double c[K];
        for (int i = 0; i < K - 2; i++) c[i] = D[i][j];
        forward(B, K - 2, c); backward(B, K - 2, c);
        for (int i = 0; i < K - 2; i++) { s.F[i + 1][j] = c[i]; for (int q = 0; q < K; q++) S[q][j] += D[i][q] * c[i]; }
    }
    /* shrinkage: constant and slope get a small penalty too. mgcv gives a tenth of the smallest of the others to one direction and
       a hundredth to the next, but which mix of constant and slope comes first is up to rounding there; here both get the mean */
    eigen(S, V, K);
    double ev[K]; int order[K];
    for (int i = 0; i < K; i++) { ev[i] = S[i][i]; order[i] = i; }
    for (int i = 0; i < K; i++) for (int j = i + 1; j < K; j++) if (ev[order[j]] > ev[order[i]]) { int q = order[i]; order[i] = order[j]; order[j] = q; }
    ev[order[K - 2]] = ev[order[K - 1]] = 0.055 * ev[order[K - 3]];
    for (int i = 0; i < K; i++) for (int j = 0; j < K; j++) { S[i][j] = 0; for (int q = 0; q < K; q++) S[i][j] += V[i][q] * ev[q] * V[j][q]; }
    /* the smooth sums to zero over the data, beside an intercept: Z holds a basis of what is left (a Householder reflection) */
    double sum[K] = {0}, row[K], Z[K][K] = {{0}};
    for (int i = 0; i < n; i++) { spline_row(&s, (x[i] - from) / unit, row); for (int k = 0; k < K; k++) sum[k] += row[k]; }
    double len = 0, vv = 0;
    for (int k = 0; k < K; k++) len += sum[k] * sum[k];
    len = sqrt(len);
    double r[K];
    for (int k = 0; k < K; k++) r[k] = sum[k];
    r[0] += sum[0] >= 0 ? len : -len;
    for (int k = 0; k < K; k++) vv += r[k] * r[k];
    for (int k = 0; k < K; k++) for (int j = 1; j < K; j++) Z[k][j] = (k == j) - 2 * r[k] * r[j] / vv;      /* column 0 is the intercept */
    Model m = { .n = n };
    double mean = 0;
    for (int i = 0; i < n; i++) mean += y[i] / n;
    for (int i = 0; i < n; i++) {
        double b[K] = { 1 };
        spline_row(&s, (x[i] - from) / unit, row);
        for (int j = 1; j < K; j++) for (int k = 0; k < K; k++) b[j] += row[k] * Z[k][j];
        for (int j = 0; j < K; j++) { m.xy[j] += b[j] * (y[i] - mean); for (int k = 0; k < K; k++) m.xx[j][k] += b[j] * b[k]; }
        m.yy += (y[i] - mean) * (y[i] - mean);
    }
    for (int i = 1; i < K; i++) for (int j = 1; j < K; j++) for (int p = 0; p < K; p++) for (int q = 0; q < K; q++) m.pen[i][j] += Z[p][i] * S[p][q] * Z[q][j];
    /* the smoothness: the best of a coarse search over 24 powers of ten, then refined */
    Mat chol;
    double beta[K], scale, best = INFINITY, at = 0, trace = 0, trace_pen = 0;
    for (int i = 1; i < K; i++) { trace += m.xx[i][i]; trace_pen += m.pen[i][i]; }
    double centre = log(trace / trace_pen), step = log(10) / 4;
    for (int i = -48; i <= 48; i++) { double v = reml(&m, exp(centre + i * step), chol, beta, &scale); if (v < best) { best = v; at = centre + i * step; } }
    double lo = at - step, hi = at + step, g = (sqrt(5) - 1) / 2;
    for (int i = 0; i < 40; i++) {
        double a = hi - g * (hi - lo), b = lo + g * (hi - lo);
        if (reml(&m, exp(a), chol, beta, &scale) < reml(&m, exp(b), chol, beta, &scale)) hi = b; else lo = a;
    }
    double lambda = exp((lo + hi) / 2);
    if (!isfinite(reml(&m, lambda, chol, beta, &scale))) return false;
    t->x0 = from; t->x1 = to;
    for (int i = 0; i <= TREND; i++) {
        double b[K] = { 1 }, fit = mean, var = 0;
        spline_row(&s, (double)i / TREND * (K - 1), row);
        for (int j = 1; j < K; j++) for (int k = 0; k < K; k++) b[j] += row[k] * Z[k][j];
        for (int j = 0; j < K; j++) fit += b[j] * beta[j];
        forward(chol, K, b);
        for (int j = 0; j < K; j++) var += b[j] * b[j];
        t->y[i] = fit;
        t->half[i] = 1.959963984540054 * sqrt(var * scale);
    }
    return true;
}
