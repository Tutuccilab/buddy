/* reading.h - step 1 ("read"): the microscope file (.vsi or a TIFF stack) and the DIC image become the files of an
   image folder: <channel>.tif, DIC.tif, projections/<channel>_max.tif. The port of buddy/reading/readers.py and
   tiff_input.py; the files are written as Python (tifffile, skimage.io.imsave) writes them. */
#ifndef READING_H
#define READING_H
#include "image.h"
#include "json.h"

/* ---- step 1 ----
   What step 1 found. Python keeps none of this in img.json except the channel names (see read_results):
   the sizes are for the log and for the caller's checks. */
typedef struct {
    StrList channels;             /* the names written, in the order of Python's image.mrna: <name>.tif and
                                     projections/<name>_max.tif exist for each (the "mrna" of the config entries) */
    StrList sources;              /* for each: where it came from, e.g. "CY5" or "channel 2 (CY5)" */
    PType type;                   /* of the channel stacks */
    int planes, height, width;    /* Z, Y, X of the channel stacks */
    PType dic_type;
    int dic_planes, dic_height, dic_width;      /* DIC.tif (dic_planes is 1 for the usual 2D image) */
    bool dic_from_stack;          /* the DIC image was a channel of the TIFF stack, not a file of its own */
    double seconds;               /* time taken: "01-configure" of img.json's "time" */
} ReadResult;

/* Reads image_file (.vsi with its _<name>_ folder, or a .tif / .tiff stack) and writes the image folder (made when
   missing). dic_file: the 2D DIC image, or NULL to take the DIC channel of a TIFF stack ("dic_channel").
   channels: the validated "channels" block {name: {"filter", "mrna", "tiff_channel", ...}}.
   parameters: a block holding "dic_channel" and "tiff_axes" (the flat parameters or "tiff_input"); may be NULL.
   Fails (see base.h) with a message that says what to change; DIC.tif is written last, so a folder
   with a DIC.tif is complete. */
ReadResult read_step(const char *image_file, const char *dic_file, const char *image_folder, const Json *channels, const Json *parameters);
void read_result_free(ReadResult *r);
/* The "results" dict of img.json after step 1: {name: {}} for every channel but DAPI, in r's order (Image.read_image),
   and "settings": {"read": {"channels": {name: filter}}} (Image.record_settings). */
Json *read_results(const ReadResult *r, const Json *channels);

/* ---- TIFF stacks as input (tiff_input.py) ---- */
typedef struct {
    char axes[12];                /* as tifffile names them: "ZCYX", "QQYX" (no axis names), "IYX" (plain pages) */
    int shape[10], dims;
    StrList channel_names;        /* from the OME-XML or the ImageJ labels; empty when the file has none */
    bool ome, imagej;
    PType type;
    int planes;                   /* pages in the file */
} StackInfo;
bool stack_info(const char *path, StackInfo *info);             /* is_stack(): false for a 2D image or another file type */

/* A TIFF stack read into memory (for looking at it, nothing is written): the channels of the config found in it, and
   its DIC channel (dic.p = NULL when the stack has none). */
typedef struct { StrList names; Arr *stacks; Arr dic; } StackRead;
StackRead read_stack_memory(const char *image_file, const Json *channels, const Json *parameters);

/* ---- the files of an image folder ---- */
void save_channel_stack(const char *image_folder, const char *name, Arr stack);     /* <name>.tif (OME-TIFF) + its projection */
void save_projection(const char *stack_file, Arr stack);        /* projections/<stem of stack_file>_max.tif next to it */
Arr channel_projection(const char *image_folder, const char *channel);              /* Image.max_projection(): from <channel>.tif */

/* ---- TIFF files laid out as tifffile writes them ---- */
void tiff_save_plain(const char *path, Arr a, bool stack);      /* io.imsave(path, a): not compressed; stack = false: plane 0 as a 2D image */
void tiff_save_ome(const char *path, Arr a, const char *channel);   /* tifffile.imwrite(ome=True, compression="zlib", axes ZYX, one named channel) */
#endif
