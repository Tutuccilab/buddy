/* cleanup.h - tidying the masks after Omnipose (buddy/segmentation/cleanup.py). */
#ifndef CLEANUP_H
#define CLEANUP_H
#include "image.h"
typedef struct {
    int min_cell_area;         /* cells smaller than this (px) are dropped; 20 */
    int expand_px;             /* cells are grown by this many px; 0 */
    bool remove_edge_cells;    /* drop cells that touch the image border */
    /* filled in: */
    int without_dapi, too_small, edge_cells_removed, nuclei_without_cell;
} CleanUp;
/* cells and nuclei: h x w labels, changed in place. Labels keep their numbers. */
void clean_up_masks(i32 *cells, i32 *nuclei, int h, int w, CleanUp *c);
/* the objects that were dropped because they have no nucleus: in raw, not in cells, large enough and not at the image border */
void left_out_objects(const i32 *raw, const i32 *cells, int h, int w, int min_cell_area, i32 *out);
Arr labels_arr(const i32 *labels, int h, int w);       /* as the smallest unsigned type that holds them (8, 16 or 32 bit) */
i32 *labels_from(Arr a);                               /* any whole-number image -> labels */
#endif
