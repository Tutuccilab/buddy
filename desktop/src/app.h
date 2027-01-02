/* app.h - the program: one window with the image in the middle, the layers on the left and the three panels of the
   napari plugin on the right (buddy pipeline, Spot tuning, Correct images). Shared by the app_*.c files. */
#ifndef APP_H
#define APP_H
#include "ui.h"
#include "viewer.h"
#include "engine.h"

typedef struct { char mrna[64], filter[64], threshold[16]; int cmap; } ChannelRow;
typedef struct {
    int organism;
    ChannelRow channel[24];
    int channels;
    double min_cell_area, expand_px;
    bool remove_edge, use_gpu, gpu_spots, bud_enabled;
    int bud_model, if_processed, detector;
    char ash_channel[64], patch_size[64], sigma[64], scale[64], spot_radius[64], network[2048];
    double alpha, beta, gamma;
    char cell_model[64], nucleus_model[64];
    bool tile, use_preset;
    double min_size, nuclei_min_size, cells[3], nuclei[3];
    char inputdir[2048], outputdir[2048], save_path[2048], status[512];
    bool status_bad;
    Json *loaded;                  /* the file the form was filled from (keeps the blocks that have no fields) */
    u32 bad;                       /* fields that cannot be saved as they are (bits, see app_config.c) */
} ConfigForm;

typedef struct {
    Viewer *viewer;
    int panel, sub[3], config_tab;         /* which panel and which tab of it is shown */
    int left_w, right_w;
    bool quit;
    /* the experiment: shared by the Pipeline and the Correct images panels */
    char cfg_file[2048], inputdir[2048], outputdir[2048];
    char models[2048];                          /* the chosen folder of the model files; "" = "models" next to the program */
    char status[600];                      /* right side of the status bar: what the program is doing */
    int jobs;                              /* background jobs that are running */
    ConfigForm form;
} App;
extern App A;

/* ---- app.c ---- */
typedef void (*JobFn)(void *ctx);                          /* in a worker thread, inside a TRY block */
typedef void (*JobDone)(void *ctx, const char *error);     /* in the window's thread; error NULL: all went well */
void app_job(const char *what, JobFn fn, JobDone done, void *ctx);
void app_error(const char *what, const char *message);     /* a dialog */
void app_status(const char *fmt, ...) PRINTF(1, 2);
void app_toast(bool bad, const char *fmt, ...) PRINTF(2, 3);   /* a short message over the image that goes away by itself */
void app_canvas_messages(Rect canvas);                     /* that message, and the sign that a background job runs */
/* what a tab holds comes in with a short slide when another tab is chosen: before drawing it, and after */
Rect app_page_begin(const char *name, int page, Rect r);
void app_page_end(Rect r);
Rect app_field(Rect *col, const char *label);              /* a row: the label on the left, the returned rectangle for the field */
bool app_path_row(Rect *col, const char *label, char *buf, int cap, PickMode mode, const char *ext, const char *title);   /* true when it changed */
void app_note(Rect *col, const char *text, bool bad);
void app_models_changed(void);                             /* A.models was changed: remember it and tell the engine */
void app_set_config(const char *path);                     /* a config file was chosen: fill in the folders, load it in the Config tab */
/* leave the open image: asks to save unsaved corrections first, then calls go(ctx) (not at all after Cancel) */
void app_leave_image(void (*go)(void *ctx), void *ctx);
EngineNotify app_engine_notify(void);                      /* hands the events of the engine to pipeline_event() in the window thread */

/* ---- live.c: the picture in the middle while the steps run ---- */
void live_take(EnginePreview *p);                          /* takes it over */
void live_start(void);                                     /* a step starts */
void live_event(const EngineEvent *e);
bool live_canvas(Rect r);                                  /* draws it; false: nothing to show */
int live_caption_height(Rect canvas);                      /* the lines below it (what is done, the counts); 0: none */
void live_caption(Rect r);
const char *live_image(void);                              /* the image it shows */
bool live_place(double *zoom, double *ox, double *oy, int *w, int *h);     /* where the picture lies, as in Viewer; the size of the canvas */
void live_clear(void);
void pipeline_image_size(double megapixels);              /* of the images of the running step: for the time left */

/* ---- the panels ---- */
void pipeline_panel(Rect r);                               /* app_pipeline.c */
void pipeline_tick(void);
void pipeline_event(const EngineEvent *e);
void pipeline_log(const char *line);
void pipeline_open_review(void);                           /* step 4: the results in Correct images */
bool pipeline_running(void);
bool pipeline_busy(void);                                  /* idem, or another step follows */
void pipeline_run_all(void);                               /* Run 1-3 */
extern bool pipeline_away;
void pipeline_queue_add(const char *folder);                 /* one more folder for steps 1-3, or all experiments in it */
const char *pipeline_queue_output(int i);                  /* the results folder of row i of the queue; NULL: no such row */
bool pipeline_brief(char *out, size_t cap);                /* "Steps 1-3: about 2 min left"; false: nothing runs */
double pipeline_run_seconds(void);                         /* since the start of the last run */
void config_panel(Rect r);                                 /* app_config.c */
void config_load(const char *path, bool quiet);
void config_defaults(void);
void config_set_value(const char *cfg_file, const char *block, const char *key, Json *value);   /* change one setting in a config file */
/* automatic contrast limits of a picture; kind: "dic", "dapi", "raw", "filtered"; spots_file: <channel>_spots.npy or NULL */
bool app_auto_contrast(Arr a, const char *kind, const char *spots_file, double shown[2], double full[2]);
void tuning_open_file(const char *path);
bool tuning_test_glint(Buf *report, bool *good);
void tuning_panel(Rect r);                                 /* app_tuning.c */
void review_panel(Rect r);                                 /* app_review.c */
void review_open_folder(const char *folder);               /* one image folder (with img.json), without a config */
void review_open_experiment(void);                         /* "Open images" */
bool review_unsaved(void);
void review_channel_buttons(Rect *col);                    /* per-channel show/hide buttons above the layer list */
void review_show_result(const char *stem);                 /* a step is done: the image and its layers take the place of the live view */
void review_tick(void);                                    /* once per frame: opens it as soon as nothing else is loading */
bool review_shows_result(void);
const char *review_result_name(void);                      /* the image that is shown after a run; NULL: none */
int review_stage_of(const char *name);                     /* EngineStage of an image in the output folder; reads the list when asked for the first time after a step */
const char *review_open_folder_name(void);                 /* the folder with its files */
const char *review_open_name(void);                        /* the image that is open for corrections or shown after a run, "" without one */
void review_go(const char *name);                          /* shows that image of the run */
void review_result_browse(Rect *line);                     /* the arrows to the other images of the run */
void review_open_image(const char *folder);                /* for the plots: the image in this folder, in the panel that is in view */
void review_check(void);                                   /* step 4 */
void review_results_changed(void);                         /* after a pipeline step: the open image is read again */
void review_save(void (*then)(void *ctx), void *ctx);
void review_keys(void);
#endif
