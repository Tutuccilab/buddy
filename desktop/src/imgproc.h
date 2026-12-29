/* imgproc.h - image operations. They follow SciPy / scikit-image, so that results can be compared with the Python version. */
#ifndef IMGPROC_H
#define IMGPROC_H
#include "image.h"

/* ---- numbers ---- */
double quantile_f32(const float *v, size_t n, double q);          /* 0..1, linear interpolation */
double quantile_f64(const double *v, size_t n, double q);
double quantile_u16(const u16 *v, size_t n, double q);
void select_f64(double *v, size_t n, size_t k);                   /* v[k] ends up in its sorted place */
double median_f64(double *v, size_t n);                           /* changes the order of v */
i64 round_even(double x);                                         /* .5 to the even neighbour, as Python does */

/* ---- labels ---- */
/* connected parts of equal, non-zero value, numbered 1.. in reading order; full: diagonal neighbours count too */
int label_parts(const i32 *v, int d, int h, int w, bool full, i32 *out);
int label_mask(const u8 *mask, int d, int h, int w, bool full, i32 *out);
int renumber(i32 *v, size_t n);                                   /* 1, 2, .. in order of first appearance; returns the count */
int compact(i32 *v, size_t n);                                    /* 1, 2, .. in increasing order of the old labels */
i32 max_label(const i32 *v, size_t n);
void clear_border(i32 *v, int h, int w);
void expand_labels(const i32 *v, int h, int w, double distance, i32 *out);
void remove_small_holes(u8 *mask, int h, int w, double max_area); /* holes smaller than max_area (4-connected background) */

/* ---- shape of labelled objects ---- */
typedef struct {
    i32 label;
    int y0, x0, y1, x1;                    /* bounding box, y1 / x1 not included */
    double area, cy, cx;
    double major, minor, orientation, eccentricity;
    double perimeter, area_convex, solidity;                      /* only with full = true */
} Region;
typedef struct { Region *v; int n, cap; } Regions;                /* in order of label */
Regions region_props(const i32 *labels, int h, int w, bool full);

/* ---- distances ---- */
void edt(const u8 *mask, int h, int w, float *dist, i32 *nearest);    /* distance to (and index of) the nearest 0 pixel */
void edt_labels(const i32 *labels, int h, int w, float *dist);        /* distance to the nearest pixel with another label */

/* ---- resampling ---- */
float *zoom_f32(const float *v, int h, int w, int oh, int ow, int order);   /* order 1 or 3, corner pixels aligned */

/* ---- filters (double) ---- */
typedef enum { EDGE_REFLECT, EDGE_NEAREST } Edge;                 /* d c b a | a b c d | d c b a    or    a a a a | a b c d | d d d d */
typedef struct { double *w; int radius; } Kernel;                 /* w[0..2 radius] */
Kernel gauss_kernel(double sigma, int order, double truncate);    /* order 0, or 2 = second derivative */
void filter_planes_yx(const double *in, double *out, int h, int w, Kernel ky, Kernel kx, Edge e);   /* one plane; in != out */
#endif
