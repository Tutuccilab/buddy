/* image.h - 2D / 3D pixel arrays, TIFF and NumPy files, tables (CSV). */
#ifndef IMAGE_H
#define IMAGE_H
#include "base.h"

typedef enum { U8, I8, U16, I16, U32, I32, F32, F64, I64 } PType;
typedef struct { PType type; int d, h, w; void *p; } Arr;      /* d planes of h x w pixels */
int type_size(PType t);
Arr arr_new(PType t, int d, int h, int w);
void arr_free(Arr *a);
static inline size_t arr_count(Arr a) { return (size_t)a.d * (size_t)a.h * (size_t)a.w; }
static inline void *arr_plane(Arr a, int z) { return (char *)a.p + (size_t)z * (size_t)a.h * (size_t)a.w * (size_t)type_size(a.type); }
double arr_get(Arr a, size_t i);
Arr arr_to(Arr a, PType t);                                    /* converted copy (numbers unchanged) */
Arr max_project_all_cores(Arr stack);                          /* the same, for the window: never on the window thread beside a step */
Arr max_project(Arr stack);                                    /* same type, d = 1 */

/* ---- TIFF ---- */
typedef struct {
    Arr plane0;                   /* type and size of the planes (p = NULL) */
    int planes;                   /* IFDs of that size and type */
    char *description;            /* ImageDescription of the first page (OME-XML, ImageJ, tifffile JSON) */
    char axes[8];                 /* e.g. "ZCYX"; "YX" for one plane, "" when a stack has no axis information */
    int shape[8];
    StrList channels;             /* names, empty when there are none */
} TiffInfo;
TiffInfo tiff_info(const char *path);
Arr tiff_read(const char *path);                               /* all planes, in file order */
Arr tiff_read_range(const char *path, int first, int count, int step);
void tiff_keep_max(const char *path, Arr max);                  /* the projection of the stack just written to path, for tiff_read_max */
Arr tiff_read_max(const char *path);                           /* maximum projection without loading the whole stack */
void tiff_write(const char *path, Arr a, const char *ome_channel);   /* ome_channel != NULL: zlib-compressed OME-TIFF (ZYX) */

/* ---- .npy ---- */
typedef struct { i64 *v; int n, cols; } Table;                 /* n rows of whole numbers */
Table npy_read(const char *path);
void npy_write(const char *path, Table t);

/* ---- CSV ---- */
typedef struct { StrList names; int rows; char ***cell; } Csv; /* cell[row][column] */
Csv csv_read(const char *path);
int csv_col(const Csv *c, const char *name);                   /* -1 when absent */
double csv_num(const Csv *c, int row, int col, double fallback);
void csv_field(Buf *b, const char *text, bool first);          /* quoted when needed */
#endif
