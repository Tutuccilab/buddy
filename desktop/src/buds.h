/* buds.h - which cell is a bud of which mother: the bud model (buddy/buds/bud_model.py) and the mask tools that the
   correction screen uses to link and merge buds by hand (buddy/buds/bud_tools.py). */
#ifndef BUDS_H
#define BUDS_H
#include "nn.h"

#ifndef BUD_MASK_VALUE
#define BUD_MASK_VALUE
enum { BUD = 1 };                 /* also in engine.h */
#endif
enum { BACKGROUND = 2, MOTHER = 3 };           /* values of a bud mask */

typedef struct {
    Net *net;
    char name[32];             /* "DIC_DAPI_only" or "with_ASH1CLB2" */
    bool uses_ash;
    double cut_off;            /* 0.5 */
    bool snap;                 /* true */
    int dic_rotation;          /* -1 = measured per image, 0-3 = quarter turns */
} BudModel;
const char *bud_model_file(const char *name);                 /* file name of the weights; NULL for an unknown model */
BudModel bud_model_load(const char *name, const char *weights_file);

typedef struct { i32 label; double p_unbudded, p_budded, p_bud, strength; } BudCell;
typedef struct { i32 mother; int bud_px; double strength; bool close_call, snapped; } BudPair;
typedef struct { i32 label; char flag[24], reason[96]; int y0, x0, y1, x1; } BudFlag;
typedef struct {
    int h, w;
    i32 *cell_masks;           /* buds merged into their mother */
    u8 *bud_masks;             /* BUD / BACKGROUND / MOTHER */
    BudCell *cells; int n_cells;
    BudPair *pairs; int n_pairs;
    BudFlag *flags; int n_flags;
    int rotation;              /* quarter turns applied to the crops */
    double light_angle, light_consistency; int light_cells;       /* measured DIC lighting; angle NAN when no cell was usable */
} BudResult;
/* dic, dapi, ash: 2D images of their own size (cut or zero-filled to h x w); ash = NULL for the model without it.
   dapi and ash are maximum projections. cells: h x w labels. left_out: h x w labels of the objects that the clean-up dropped
   because they have no nucleus, or NULL; those that look like a bud beside a cell without one are flagged, nothing else. */
BudResult buds_classify(const BudModel *m, const float *dic, int dic_h, int dic_w, const float *dapi, int dapi_h, int dapi_w,
                        const float *ash, int ash_h, int ash_w, const i32 *cells, const i32 *left_out, int h, int w);
void buds_free(BudResult *r);
void buds_write_csv(const BudResult *r, const char *flags_file, const char *pairs_file, const char *cells_file);

/* DIC lighting direction (degrees), how consistent it is over the cells (0-1) and the number of cells measured */
void dic_light_direction(const float *dic, const i32 *cells, int h, int w, double *angle, double *consistency, int *n_cells);
int rotation_to_reference(double angle);

/* ---- by hand (bud_tools.py) ---- */
typedef struct { i32 mother, own; } BudLink;            /* per connected bud area; 0 = none */
typedef struct {
    i32 *bud_labeled;          /* h x w: label of the mother under every assigned bud pixel */
    i32 *bud_cc;               /* h x w: number of the bud area, 1.. */
    BudLink *links;            /* links[area - 1] */
    int n;
} BudAssignment;
BudAssignment assign_buds_to_mothers(const i32 *cells, const u8 *bud_masks, int h, int w);
i32 *merge_buds_into_mothers(const i32 *cells, const BudAssignment *a, int h, int w);
void bud_assignment_free(BudAssignment *a);
/* automatic first guess: small cells are buds. seed: h x w bud mask */
void build_bud_seed(const i32 *cells, int h, int w, double bud_area_fraction, const u8 *keep_bud_mask, u8 *seed);
#endif
