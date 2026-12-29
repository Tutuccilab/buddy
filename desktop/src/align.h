/* align.h - shifts the DIC frame (DIC image and cell masks) onto the fluorescence frame, where the spots were found.
   A port of buddy/spots/alignment.py: a random search over shifts, scored on a distance map of the cells, then a
   search around the best one. */
#ifndef ALIGN_H
#define ALIGN_H
#include "image.h"

typedef struct {
    int n_iter;                   /* random shifts tried: 4000 */
    int max_shift;                /* largest shift tried in y and x: 200 */
    int radius;                   /* half-width of the search around the best random shift: 20 */
    double cutoff;                /* distance (pixels) at which the cost of a spot outside the cells stops growing: 50 */
    u64 seed;                     /* of np.random.default_rng: 0 */
} AlignSettings;
AlignSettings align_defaults(void);

/* h x w doubles: the distance of every pixel to the nearest mask pixel (> 0), at most cutoff */
double *distance_map(Arr masks, double cutoff);
/* minus the mean of the map under the spots (columns z, y, x) moved by (dy, dx); -inf when no spot lands on the map */
double shift_score(Table spots, const double *dist, int h, int w, int dy, int dx);
/* mask_shift: (dy, dx) to move the masks and the DIC image by; spot_shift: what moves the spots onto the masks (the opposite) */
void estimate_shift(Table spots, Arr masks, const AlignSettings *s, int mask_shift[2], int spot_shift[2]);

Arr pad_image(Arr a, int h, int w);              /* the top-left h x w pixels on a canvas of zeros */
Arr shift_image(Arr a, int dy, int dx);       /* moved by whole pixels, zeros come in (scipy.ndimage.shift, order 0) */

typedef struct {
    int mask_shift[2], spot_shift[2];         /* dy, dx */
    int target_h, target_w;                   /* canvas: large enough for the images and for every spot */
    int n_spots;
    bool from_pp;                             /* "cell_mask_source": "pp" in img.json (always true for a new record) */
} Alignment;

typedef struct {
    const char *cell_masks;                   /* DIC_masks_pp.tif */
    const char *dic;                          /* DIC.tif, may be missing (or NULL) */
    const char *aligned_cell_masks;           /* written: aligned_DIC_masks.tif */
    const char *aligned_dic;                  /* written: aligned_DIC.tif */
    const char *corrected_cells;              /* corrected/DIC_corrected_masks.tif, only used with overwrite_corrected */
    const char *shift_masks;                  /* NULL (as Python buddy: the shift is found with cell_masks) or the masks to find
                                                 the shift with: DIC_masks.tif, every cell Omnipose found. cell_masks are moved. */
} AlignFiles;

/* alignment.align_image: estimates the shift from the spots of all channels (columns z, y, x) and writes the moved
   cell masks and DIC image. previous: the record of an earlier run (NULL = none), so that existing corrected masks
   are only moved by the change in shift. Returns false when there are no spots or no cell masks.
   aligned_masks / aligned_dic (may be NULL) receive the moved images (aligned_dic->p = NULL without a DIC image). */
bool align_image(const AlignFiles *f, Table spots, const Alignment *previous, bool overwrite_corrected,
                 const AlignSettings *s, Alignment *record, Arr *aligned_masks, Arr *aligned_dic);
#endif
