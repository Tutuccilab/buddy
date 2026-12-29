/* engine_internal.h - what the two halves of the engine share: the checked config and the image list logic of
   engine_files.c, used by pipeline.c. Not for the window (that uses engine.h only). */
#ifndef ENGINE_INTERNAL_H
#define ENGINE_INTERNAL_H
#include "engine.h"

/* A checked config (validate() of buddy/config.py). */
typedef struct {
    Json *flat;                    /* the "parameters" of buddy <= 0.5: all settings of steps 1-3 in one dict */
    Json *omni;                    /* cell_model, nucleus_model, tile, use_preset, cells, nuclei */
    Json *channels, *bud, *cell_flags, *cell_cycle, *experiments;
    const char *policy, *inputdir, *outputdir;
} Config;

Json *engine_load_config(const char *cfg_file, const char *inputdir, const char *outputdir);   /* folders made absolute / replaced */
Config engine_validate(const Json *cfg);
Json *engine_preset(const char *organism);                 /* Omnipose preset of the cells; NULL = of the nuclei */
Json *engine_step_settings(const Config *c, EngineStep step);     /* what img.json -> results -> settings records for a step */
char *engine_stem_of(const char *file_name);
/* engine_plan() and the image folders the step has to do: the new ones, and with overwrite the changed ones */
EnginePlan engine_plan_todo(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite, StrList *todo);
#endif
