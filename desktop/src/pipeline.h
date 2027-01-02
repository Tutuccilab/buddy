/* pipeline.h - the steps of the analysis, image by image (buddy/pipeline.py with image.py, experiment.py, paths.py and the
   image loop of the napari panel). engine.c runs it in a thread for the window; cli.c runs it from the command line. */
#ifndef PIPELINE_H
#define PIPELINE_H
#include "engine.h"

typedef struct {
    const char *cfg_file;
    const char *inputdir, *outputdir;      /* replace the folders of the config file; NULL or "" = those of the file */
    EngineStep step;
    bool overwrite;                        /* images already processed with other settings: do them again */
    EngineNotify notify;                   /* may be NULL */
    void *user;
} PipelineRun;

/* Runs one step for all images that need it and returns when it is done. Reports through notify and log_line();
   the last event is always ENGINE_FINISHED. Returns the number of images that failed, -1 when the step itself failed. */
int pipeline_run(const PipelineRun *run);
void pipeline_stop_after_image(void);      /* the running step ends after the image it is working on */

/* Where a file of weights is: models/ next to the program, the program's folder, ~/.cellpose/models, `extra_dir`
   (may be NULL). When it is nowhere it is downloaded from `url` with the system's curl (url may be NULL); fails
   with where to get the file and where to put it. */
char *find_weights(const char *file, const char *extra_dir, const char *url);
void models_folders(const char *chosen, const char *worked);   /* more folders to look in ("" or NULL: none) */
const char *models_found_in(void);                             /* the folder a model was last found in; "" = none yet */
#endif
