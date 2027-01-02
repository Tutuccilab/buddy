/* spots.h - RNA spots of a fluorescence stack: in-focus planes, background filter, LoG detection, threshold, dense regions.
   A port of buddy/spots/detection.py and of the Big-FISH functions it calls; results are compared with the Python version. */
#ifndef SPOTS_H
#define SPOTS_H
#include "image.h"
#include "imgproc.h"
#include "rng.h"

typedef struct {
    double scale[3];              /* voxel size z, y, x (nm) */
    double spot_radius[3];        /* expected spot radius z, y, x (nm) */
    double sigma[3];              /* background filter z, y, x (pixels) */
    double threshold;             /* of the LoG image; NAN = automatic */
    double alpha, beta, gamma;    /* dense regions (Big-FISH decompose_dense): 0.5, 2, 1 */
    u32 seed;                     /* for the choice of spots that make the reference spot: 0 */
} SpotSettings;
SpotSettings spot_defaults(void); /* scale, spot_radius and sigma are 0 and must be set */
void spot_radius_px(const SpotSettings *s, double px[3]);     /* spot_radius / scale: sigma of the LoG filter and minimal distance */

/* ---- in-focus planes ---- */
void densest_patch(Arr mask, int patch_h, int patch_w, int *y, int *x);   /* top-left corner of the patch with the most mask pixels */
typedef struct {
    int z_max_focus, ifx_1, ifx_2;        /* sharpest plane; spots are kept in planes ifx_1 <= z < ifx_2 */
    bool at_edge;                         /* the range ran into the first or last plane (Python logs a warning) */
    int n;                                /* planes */
    double *projected, *smoothed;         /* focus score per plane, raw and smoothed (n values each) */
} Focus;
Focus find_focus(Arr stack, int patch_y, int patch_x, int patch_h, int patch_w);
void focus_free(Focus *f);

/* ---- the stages of the detection (stack: U16; every result is a new array) ---- */
/* scipy.ndimage.gaussian_filter of a stack of doubles: sigma and order (0, or 2 = second derivative) per axis z, y, x */
void gauss_filter3(const double *in, double *out, int d, int h, int w, const double sigma[3], const int order[3], Edge e);
void spots_use_card(bool on);      /* "gpu_spot_detection": the two filters below on an NVIDIA card when cuda_start() found one; same numbers */
bool spots_on_card(void);          /* the last filter ran on the card */
Arr remove_background(Arr stack, const double sigma[3]);       /* stack - gaussian(stack), never below 0 */
Arr log_filter(Arr filtered, const double sigma[3]);           /* -Laplacian of Gaussian, negative values 0 */
Arr local_maxima(Arr log_image, const double distance[3]);           /* U8: 1 where a pixel is the largest of its neighbourhood */

typedef struct {
    double *threshold, *count;    /* candidate thresholds and the smoothed log of the number of spots above each */
    int n;
    int end_range;                /* largest candidate that was tried */
    double chosen;                /* where the curve bends; NAN when there are no spots */
} ThresholdCurve;
ThresholdCurve threshold_curve(Arr log_image, Arr maxima);
void curve_free(ThresholdCurve *c);
Table spots_above(Arr log_image, Arr maxima, double threshold);      /* z y x: one spot per connected group of maxima above the threshold */

/* ---- detection as detection.detect_spots does it ---- */
typedef struct {
    Table spots;                  /* z y x intensity filtered_intensity, only planes ifx_1 <= z < ifx_2 (the columns of {channel}_spots.npy) */
    double threshold;             /* the threshold used; NAN = automatic and none found (no spots) */
    ThresholdCurve curve;         /* automatic threshold only (n = 0 otherwise) */
    Arr log, maxima;              /* only with keep = true */
} Detection;
Detection detect_spots(Arr stack, Arr filtered, int ifx_1, int ifx_2, const SpotSettings *s, bool keep);
void detection_free(Detection *d);
extern double spot_seconds[3];    /* of the last detect_spots: LoG filter, local maxima, threshold and spots (for the log) */

/* ---- dense regions ---- */
typedef struct {
    double mu[3], sigma_z, sigma_yx, amplitude, background;    /* nm; fitted gaussian of the reference spot */
    int evaluations, status;      /* of the least-squares fit: status 1..4 = converged (as scipy.optimize.least_squares) */
} SpotFit;
Arr reference_spot(Arr image, Table spots, const double scale[3], const double radius[3], double alpha, Mt *random);
SpotFit fit_spot(Arr reference, const double scale[3], const double radius[3]);

typedef struct {
    Table spots;                  /* z y x ({channel}_decomposed_spots.npy) */
    Table regions;                /* z y x nb_rna area mean_intensity index ({channel}_dense_regions.npy) */
    Arr reference;                /* the reference spot ({channel}_reference_spot.tif) */
    SpotFit fit;                  /* status 0 when no fit was made */
    i64 region_threshold;         /* regions are the connected pixels of the denoised stack above it; -1 = not reached */
    Arr denoised;                 /* only with keep = true */
} Decomposition;
Decomposition decompose_spots(Arr stack, Table spots, const SpotSettings *s, bool keep);    /* spots: the first 3 columns are used */
void decomposition_free(Decomposition *d);

#endif
