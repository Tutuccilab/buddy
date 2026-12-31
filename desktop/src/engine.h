/* engine.h - everything the window (app*.c, viewer.c) asks of the analysis side, and nothing else.

   Rules for every function here:
     - no user-interface types; only base.h, image.h and json.h;
     - an error is reported with fail(): call inside a TRY block (base.h);
     - nothing here touches the window, so every function may be called from a worker thread. The functions that take
       long (marked SLOW) must be: the window calls them from a thread and stays usable. They should call
       check_cancel() now and then (cancel_requested is set when the user closes the program);
     - what a function returns belongs to the caller (mem_free / arr_free / the *_free function next to it).

   Two files implement it at the moment:
     engine_files.c   the parts that only need files and masks - real
     engine_stub.c    the computations - placeholders that fail with "not available yet"; to be replaced */
#ifndef ENGINE_H
#define ENGINE_H
#include "image.h"
#include "json.h"

/* ---- 1. the config file (buddy/config.py) -------------------------------------------------------------------- */
Json *engine_config_example(void);                    /* config_files/config_example.json: every setting at its default, with the "_about" lines */
Json *engine_config_layout(const Json *cfg);          /* checked, defaults filled in, in the layout and order of the file (comments kept);
                                                         also reads the layout of buddy <= 0.5; fails with what is wrong.
                                                         Write the result with json_config() + "\n" */
void engine_config_presets(const char *organism, double cells[3], double nuclei[3]);   /* Omnipose presets: diameter, mask_threshold, flow_threshold */

/* ---- 2. the images of an experiment ---------------------------------------------------------------------------- */
typedef enum { STAGE_NONE, STAGE_READ, STAGE_SEGMENTED, STAGE_SPOTS } EngineStage;     /* img.json -> last_run */
typedef struct {
    char *stem;                    /* name of the image = name of its folder in the output folder */
    char *source, *dic;            /* microscope file and DIC file in the input folder (names; NULL when only the output folder has it) */
    char *folder;                  /* <output folder>/<stem> */
    EngineStage stage;
    bool bud_model;                /* bud_flags.csv is there: the bud model ran */
    bool corrected;                /* corrected/bud_corrected_masks.tif is there */
} EngineImage;
typedef struct { EngineImage *v; int n, cap; StrList left_out; } EngineImages;       /* left_out: files that look like images but cannot be used: "name (why)" */
/* The images found in the input folder (.vsi with their DIC file, TIFF stacks), then the processed images of the
   output folder that have no file there (any more). cfg_file may be NULL (then only the folders are looked at). */
EngineImages engine_list_images(const char *cfg_file, const char *inputdir, const char *outputdir);
void engine_images_free(EngineImages *list);

/* ---- 3. the pipeline steps (buddy/pipeline.py, which_images.py) ------------------------------------------------ */
typedef enum { STEP_READ, STEP_SEGMENT, STEP_SPOTS, STEP_REASSIGN, STEP_COUNT } EngineStep;
typedef struct {
    int n_new, n_same, n_changed;  /* not processed yet / processed with these settings (skipped) / processed with other settings */
    bool ask;                      /* n_changed > 0 and "if_already_processed" is "ask": show `text` as a yes/no question */
    bool overwrite;                /* the answer the config gives when it is not "ask" */
    char *text;                    /* what select_images() prints: the counts, what changed, and the question */
    char *left_out; int n_left_out; /* step 1: files that cannot be used, "name (why); ..."; NULL: none */
} EnginePlan;
/* What a step would do (reads the img.json files; quick). inputdir / outputdir replace the folders of the config. */
EnginePlan engine_plan(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step);

typedef enum {
    ENGINE_PROGRESS,               /* done of total images; seconds_left < 0: not known yet; text e.g. "Read: 3/8 · about 4 min left" */
    ENGINE_STATUS,                 /* one line for the status line */
    ENGINE_WAITING,                /* a long wait without progress has started (loading a model): text says for what */
    ENGINE_DETAIL,                 /* what is being done right now: "<image>: <what>" */
    ENGINE_FINISHED                /* always the last event of a run; text = the summary, failed = number of images that failed (-1: the step itself) */
} EngineEventKind;
typedef struct {
    EngineEventKind kind;
    EngineStep step;
    int done, total, failed;
    double seconds_left;
    const char *text;              /* only valid during the call */
} EngineEvent;
typedef void (*EngineNotify)(const EngineEvent *e, void *user);        /* called from the engine's thread */
/* Start a step in a thread of its own and return at once. overwrite: the answer to the question of engine_plan().
   Everything else is reported through notify (and log_line(), see log_hook in base.h). Fails when a step is running. */
void engine_start(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite,
                  EngineNotify notify, void *user);
/* What the running step sees and finds, small enough to draw: for the live view of the window (live.c). Only made when
   somebody asks for it (the command line does not), from arrays the step has in memory anyway; it changes no result. */
typedef enum {
    PREVIEW_IMAGE,                 /* the step goes on to this image: what was there of another one is over */
    PREVIEW_PICTURE,               /* a channel (name, colormap; "DIC" in gray), its maximum projection: pic */
    PREVIEW_CELLS, PREVIEW_NUCLEI, /* the masks: labels; n of them */
    PREVIEW_SPOTS,                 /* of one channel (name): x, y in xy; n */
    PREVIEW_SHIFT,                 /* the DIC image and the cells are moved by dy, dx */
    PREVIEW_BUDS                   /* pixels of the buds: labels (1 = bud); n mother-bud pairs. In the place of the moved cells */
} PreviewKind;
typedef struct {
    PreviewKind kind;
    char image[160], name[64], colormap[32];
    int w, h, step;                /* pixels of pic / labels; one is step x step pixels of the image. xy, dy and dx count small ones too */
    u8 *pic; i32 *labels; float *xy;
    int n, cells;                  /* cells: with PREVIEW_BUDS, their number now that a bud is part of its mother */
    double dy, dx;
} EnginePreview;
extern void (*engine_preview)(EnginePreview *p);       /* called from the engine's thread; the receiver frees it */
void engine_preview_free(EnginePreview *p);
void engine_stop_after_image(void);                   /* the running step ends after the image it is working on */
bool engine_running(void);
/* How many images of the output folder each step has done (from img.json -> last_run); returns the number of images. */
int engine_done_counts(const char *outputdir, int done[STEP_COUNT]);

/* ---- 4. spot tuning (buddy/spots, napari_buddy/_widget.py); all SLOW ------------------------------------------- */
typedef struct { char *name, *colormap; Arr stack; } EngineChannel;
typedef struct { Arr dic; EngineChannel *channel; int n; } EngineRead;
EngineRead engine_read_image(const char *cfg_file, const char *image_file, const char *dic_file);   /* the channels of the config, in its order */
Arr engine_read_channel(const char *cfg_file, const char *image_file, const char *channel);         /* only this one */
void engine_read_free(EngineRead *r);
Arr engine_filter(Arr stack, const double sigma[3]);                                /* background removed; same type and size */
/* What a detection has worked out so far, for the window to draw while it goes on. A thread of its own copies it from the
   arrays the detection has in memory anyway; the detection never waits for that and its results do not depend on it. */
enum { LOOK_BLOCK = 32 };
typedef struct {
    int h, w;
    u8 *pic; int pic_ready;        /* maximum projection, 0..255, of what Glint reads (background removed, brightness made even) or of the LoG image */
    int bh, bw;                    /* Glint: the image in blocks of LOOK_BLOCK pixels */
    u8 *answer, *done;             /* h x w: the highest score of the network over all planes, 0..255; per block: it is there */
    int refs;
} EngineLook;
EngineLook *engine_look_new(int h, int w, bool glint);
void engine_look_release(EngineLook *k);                                            /* the window has its own hold on it, and so has the detection */
typedef struct { Arr log, maxima, log_projection; } EngineDetect;                                   /* LoG-filtered stack (type of the input), local maxima (U8, 0 / 1) */
EngineDetect engine_detect(Arr stack, const double scale_nm[3], const double radius_nm[3], EngineLook *look);
Table engine_threshold(Arr log, Arr maxima, double threshold);                      /* spots: z, y, x, LoG value (quick) */
/* Glint on the stacks of all spot channels of one image (same size); the spots of stacks[target]: z, y, x. The cut is
   set by all candidates of the image (the pipeline uses those inside the cells). network_file NULL or "": the one in
   the models folder. On the graphics card when there is one. */
typedef struct { float z, y, x, score; } EngineCandidate;
typedef struct { Table spots; double cut; bool no_valley, on_card; int candidates; EngineCandidate *all; } EngineGlint;     /* all: every candidate, also below the cut */
EngineGlint engine_glint(const Arr *stacks, int n, int target, const char *network_file, EngineLook *look);
/* the folders with the model files besides "models" next to the program (see find_weights in pipeline.c) */
void engine_models_folders(const char *chosen, const char *worked);
const char *engine_models_found_in(void);
/* What the decomposition of dense regions saw and fitted, for the window to draw once the result is there: around every region
   the denoised pixels, and the gaussian of one mRNA. A thread of its own copies the pixels after the calculation. */
typedef struct { int z0, y0, x0, d, h, w; u16 *v; } EngineCut;           /* a piece of the denoised stack */
typedef struct {
    EngineCut *cut; int n; int ready;      /* one per region (v NULL: no memory for it) */
    double voxel_z, voxel_yx, sigma_z, sigma_yx;       /* nm */
    double amplitude, background, level;   /* grey values; dense regions are brighter than level */
    u16 *spot; int spot_h, spot_w;         /* the average spot the gaussian was fitted to, the brightest of its planes */
    int refs;
} EngineLand;
void engine_land_release(EngineLand *k);
typedef struct { Table spots, regions; EngineLand *land; } EngineDecompose;                           /* spots: z, y, x; dense regions: z, y, x, nb_rna, area */
EngineDecompose engine_decompose(Arr stack, Table spots, const double scale_nm[3], const double radius_nm[3],
                                 double alpha, double beta, double gamma, bool want_land);       /* land: NULL when not wanted, or without a molecule */

/* ---- 5. bud masks by hand (buddy/buds/bud_tools.py); masks are h x w, cells I32, buds U8 ----------------------- */
#ifndef BUD_MASK_VALUE
#define BUD_MASK_VALUE
enum { BUD = 1 };                 /* also in buds.h */
#endif
enum { BUD_BACKGROUND = 2, BUD_MOTHER = 3 };                               /* the values of bud_corrected_masks.tif */
typedef struct { int y0, x0, y1, x1; } EngineBox;
typedef struct { EngineBox *v; int n, cap; } EngineBoxes;
/* No bud model result: every cell a mother, small cells (< 0.5 x the median area) marked as bud, buds of `earlier`
   (may be NULL) kept. Also gives the boxes of those small cells and of the cells that are not round. */
void engine_seed_buds(const i32 *cells, int h, int w, const u8 *earlier, u8 *buds, EngineBoxes *small, EngineBoxes *not_round);
/* Saving: every bud that is not linked yet gets the cell it touches most as its mother and is merged into it
   (assign_buds_to_mothers + merge_buds_into_mothers). cells is changed in place; returns the number of new links. */
int engine_link_buds(i32 *cells, const u8 *buds, int h, int w);
#endif
