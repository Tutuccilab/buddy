/* cli.c - the steps without the window:
       buddy --run config.json --step read|segment|spots|reassign|all [--overwrite] [--inputdir DIR] [--outputdir DIR]
                               [--log FILE] [--threads N]
   "all" runs read, segment and spots one after the other. Images already processed with other settings are done again
   with --overwrite or when the config says "if_already_processed": "overwrite"; otherwise they are skipped.
   Everything is written to the log file as well: --log, or buddy_log.txt in the output folder.
   The exit code is 0 when every image went well, 1 when some failed, 2 when the step itself failed. */
#include <stdio.h>
#include <stdlib.h>
#include "pipeline.h"
#include "engine_internal.h"
#ifdef _WIN32
#include <windows.h>
#endif

static void print_event(const EngineEvent *e, void *user) {
    (void)user;
    if (e->kind == ENGINE_PROGRESS || e->kind == ENGINE_WAITING) { fprintf(stderr, "%s\n", e->text); fflush(stderr); }
}

static int run_steps(const char *cfg, const char *inputdir, const char *outputdir, const char *log, bool overwrite, int first, int last) {
    volatile int code = 0;
    Guard g;
    if (TRY(&g)) {
        Json *j = engine_load_config(cfg, inputdir, outputdir);
        Config c = engine_validate(j);
        char *log_file = log ? str_dup(log) : path_join(c.outputdir, "buddy_log.txt");
        if (!log) make_dirs(c.outputdir);
        log_to_file(log_file);
        for (int s = first; s <= last && code < 2; s++) {
            EnginePlan plan = engine_plan(cfg, c.inputdir, c.outputdir, (EngineStep)s);
            PipelineRun run = { cfg, c.inputdir, c.outputdir, (EngineStep)s, plan.ask ? overwrite : (plan.overwrite || overwrite), print_event, NULL };
            int failed = pipeline_run(&run);
            if (failed < 0) code = 2; else if (failed > 0) code = 1;
        }
        guard_ok(&g);
    } else { log_line("buddy: %s", g.message); code = 2; }
    return code;
}

/* -1: not a command-line run (open the window); otherwise the exit code */
int cli_main(int argc, char **argv) {
    const char *cfg = NULL, *step_name = NULL, *inputdir = NULL, *outputdir = NULL, *log = NULL;
    bool overwrite = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (str_eq(a, "--run") && v) { cfg = v; i++; }
        else if (str_eq(a, "--step") && v) { step_name = v; i++; }
        else if (str_eq(a, "--inputdir") && v) { inputdir = v; i++; }
        else if (str_eq(a, "--outputdir") && v) { outputdir = v; i++; }
        else if (str_eq(a, "--log") && v) { log = v; i++; }
        else if (str_eq(a, "--threads") && v) {
#ifdef _WIN32
            SetEnvironmentVariableA("BUDDY_THREADS", v); _putenv_s("BUDDY_THREADS", v);
#else
            setenv("BUDDY_THREADS", v, 1);
#endif
            i++;
        }
        else if (str_eq(a, "--overwrite")) overwrite = true;
    }
    if (!cfg) return -1;
#ifdef _WIN32
    /* a program without a console window: show the text in the console it was started from, when there is one */
    if (AttachConsole(ATTACH_PARENT_PROCESS)) { freopen("CONOUT$", "w", stderr); freopen("CONOUT$", "w", stdout); }
#endif
    static const char *const names[] = { "read", "segment", "spots", "reassign" };
    int first = -1, last = -1;
    if (!step_name || str_eq(step_name, "all")) { first = 0; last = 2; }
    else for (int i = 0; i < 4; i++) if (str_eq(step_name, names[i]) || (step_name[0] == '1' + i && !step_name[1] && i < 3) || (i == 3 && str_eq(step_name, "5"))) first = last = i;
    if (first < 0) { fprintf(stderr, "buddy: --step must be read, segment, spots, reassign or all\n"); return 2; }
    return run_steps(cfg, inputdir, outputdir, log, overwrite, first, last);
}
