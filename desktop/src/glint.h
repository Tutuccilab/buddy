/* glint.h - Glint, the threshold-free spot detector: a small 3D U-Net scores every voxel, the candidates are the local
   maxima of the score, and the cut is the valley of their score histogram. A port of the Python package "glint"
   (core.py); the network file is the same one (.pt). Runs on the graphics card when one is
   switched on (cuda.h), else on the processor; the scores then differ by rounding, about 1e-6. */
#ifndef GLINT_H
#define GLINT_H
#include "image.h"

#define GLINT_FILE "glint_v5rd250_s0.pt"
#define GLINT_NO_VALLEY 0.8                 /* the cut when the histogram has no valley: keeps almost nothing */

typedef struct Glint Glint;
Glint *glint_load(const char *path);
void glint_free(Glint *g);
char *glint_card_times(const Glint *g, double all);      /* where these `all` seconds went, for the log */
void glint_use_card(bool on);               /* "gpu_spot_detection" of the config */
void glint_rest(void);                      /* after the last channel of an image: gives the card's memory back */

/* camera counts -> photo-electrons -> Anscombe units, minus a smooth background (F32) */
Arr glint_normalise(Arr stack);

typedef struct { double z, y, x; float score; int vz, vy, vx; } GlintPeak;       /* fitted position; score; voxel of the maximum */
typedef struct { GlintPeak *v; int n, cap; int tiles_run, tiles, tiles_card; } GlintPeaks;       /* tiles_card: how many of tiles_run the graphics card did */
/* norm: the normalised stacks of all spot channels; the network sees `target` and the brightest of the others.
   near (h x w, may be NULL): tiles without such a pixel are skipped, and candidates are only kept there.
   space (may be NULL) receives the network's value for every voxel: the score before the sigmoid 1 / (1 + exp(-v)),
   -infinity where nothing was computed. What is in it already (space->p) is used again, so give the same one for all
   channels of an image and free it after the last. */
GlintPeaks glint_candidates(Glint *g, const Arr *norm, int channels, int target, const u8 *near, Arr *space);

/* the automatic cut, from the candidates inside `mask` (h x w, > 0; NULL = all of them) */
double glint_valley(const GlintPeaks *p, const u8 *mask, int h, int w, int *inside);
/* z y x of the candidates with score >= cut, rounded to whole voxels */
Table glint_spots(const GlintPeaks *p, double cut, int d, int h, int w);
/* cells grown by `px` steps to the four neighbours (scipy.ndimage.binary_dilation, iterations = px) */
u8 *glint_grow(const Arr *masks, int h, int w, int px);
#endif
