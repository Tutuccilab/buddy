/* quant.h - counting (steps 3b and 5): spots per cell, mother and bud, the flags for napari and the cell-cycle phases.
   The port of buddy/quantification/spot_assignment.py, cell_flags.py and cell_cycle.py and of count_spots(), flag_cells()
   and assign_cell_cycle() of buddy/pipeline.py. The tables come out as pandas writes them, digit for digit
   (the last digit of the shape columns as Python gives it on a PC with OpenBLAS's "Haswell" kernels, see quant.c). */
#ifndef QUANT_H
#define QUANT_H
#include "image.h"
#include "json.h"

/* ---- a table of numbers, one row per cell (what Python keeps in a DataFrame) ---- */
typedef struct {
    char *name;
    bool is_float;             /* written as 12.0 (and nothing for NAN); otherwise a whole number, written as 12 */
    double *v;                 /* one value per row */
} QuantCol;
typedef struct { QuantCol *v; int n, cap; int rows; } CellTable;
int cell_col(const CellTable *t, const char *name);                    /* -1 when absent */
void cell_table_free(CellTable *t);
char *cell_table_csv(const CellTable *t);                              /* the text of DataFrame.to_csv(index=False) */
CellTable cell_table_read(const char *path);                           /* as pandas.read_csv reads it (also its rounding of the digits) */
void quant_write_text(const char *path, const char *text);             /* binary; the text already has the line ends of this system */

/* ---- spots per cell (spot_assignment.py) ----
   cell_masks     every cell one label, mother and bud share the label of the mother
   bud_labels     the bud pixels with the label of their mother; NULL = no bud compartment (no *_bud columns)
   nucleus_labels the nucleus pixels with the label of their cell
   dapi           2D maximum projection of the DAPI stack (any pixel type)
   spots          rows of z, y, x, ...;   dense: rows of z, y, x, number of RNAs, ...
   The first column is called "image_cell_id" (pipeline.count_spots renames "label" before it writes the file). */
CellTable spot_assignment(Arr cell_masks, const Arr *bud_labels, Arr nucleus_labels, Arr dapi, Table spots, Table dense);

/* ---- flags: unbudded cells with much ASH1/CLB2 (cell_flags.py) ---- */
typedef struct { double fold, nucleus_area, nucleus_intensity; int max_gap_px; } FlagSettings;
typedef struct {
    i64 label;
    const char *flag;          /* "late-M pair?" or "high ASH1/CLB2, no bud" */
    char *reason;
    int y0, x0, y1, x1;
    double ash_rel, dna_rel;   /* dna_rel: NAN = unknown */
} CellFlag;
typedef struct { CellFlag *v; int n, cap; } CellFlags;
CellFlags compute_flags(const CellTable *cells, Arr masks, FlagSettings s);     /* cells: the table of the ASH1/CLB2 channel */
char *cell_flags_csv(const CellFlags *f);
void cell_flags_free(CellFlags *f);

/* ---- cell-cycle phases (cell_cycle.py) ---- */
typedef struct { double g1_max_ash, s_g2_bud_um2, max_bud_um2, min_length_um, max_length_um; } CycleSettings;
typedef struct {
    i64 id;
    const char *phase;         /* "G1", "S", "G2", "M", "unbudded", "NA" or "not assessed" */
    char *why;
    double bud_area_um2, cell_length_um;
    i64 mother_nuclei_count, nuclei_bud_count;
    double ash_rnas;           /* NAN without the ASH1/CLB2 channel */
} CellPhase;
typedef struct { CellPhase *v; int n, cap; } CellPhases;
/* table: one channel table; ash: the table of the ASH1/CLB2 channel (its total_RNAs are used), NULL without that channel */
CellPhases assign_phases(const CellTable *table, CycleSettings s, double pixel_um, const CellTable *ash);
Json *phase_counts(const CellPhases *p);                               /* {"G1": 19, "NA": 5, ..}: only the phases that occur */
char *cell_phases_csv(const CellPhases *p);
void cell_phases_free(CellPhases *p);

/* ---- the files of one image folder (pipeline.py) ----
   The settings are the blocks of the config ("cell_flags", "cell_cycle", "bud_classification"); a missing block or
   key (NULL) has buddy's default. Each function returns what Python stores in image.results (NULL = nothing stored,
   an older entry of img.json stays as it is). */
typedef struct { Json *cell_flags, *cell_cycle; } QuantResults;

/* corrected masks, bud masks (optional), DAPI.tif, <channel>_spots.npy, <channel>_dense_regions.npy -> <channel>.csv */
void count_spots_files(const char *image_folder, StrList channels);
/* <ash channel>.csv + corrected cell masks -> cell_flags.csv (deleted when that channel has no counts) */
Json *flag_cells_files(const char *image_folder, const Json *cell_flags, const Json *bud_classification);
/* <channel>.csv -> cell_cycle.csv (deleted when switched off, or when no channel has counts); scale_yx_nm: pixel size in nm */
Json *assign_cell_cycle_files(const char *image_folder, StrList channels, const Json *cell_cycle,
                              const Json *bud_classification, double scale_yx_nm);

/* All three for one image folder. config: a dict with the blocks "cell_flags", "cell_cycle", "bud_classification" and
   the pixel size in "parameters"/"scale" or "spots"/"scale" ([z, y, x] in nm; "spots" wins, as in the config file).
   channels: the channel names of the config in their order; "DAPI" is skipped. */
void count_step(const char *image_folder, const Json *config, StrList channels, QuantResults *results);
#endif
