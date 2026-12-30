/* cli.c - the steps without the window:
       buddy --run config.json --step read|segment|spots|reassign|all [--overwrite] [--inputdir DIR] [--outputdir DIR]
                               [--log FILE] [--threads N]
   "all" runs read, segment and spots one after the other. Images already processed with other settings are done again
   with --overwrite or when the config says "if_already_processed": "overwrite"; otherwise they are skipped.
   Everything is written to the log file as well: --log, or buddy_log.txt in the output folder.
   The exit code is 0 when every image went well, 1 when some failed, 2 when the step itself failed. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pipeline.h"
#include "engine_internal.h"
#include "buds.h"
#include "cuda.h"
#include "nn.h"
#include "weights.h"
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

/* ---- buddy --gpu-timing: how long the bud network takes on the graphics card, per kernel variant and launch size ----
   Random input of the size of the real work (16 crops of 192 x 192, as for 8 cells). Writes buddy_gpu_timing.txt in the
   current folder. Results are compared with the processor, so a variant that computes something else shows. */
static double largest_difference(const Map *a, const Map *b, int n) {
    double d = 0;
    for (int i = 0; i < n; i++) {
        size_t count = (size_t)b[i].n * (size_t)b[i].h * (size_t)b[i].w * (size_t)b[i].c;
        for (size_t j = 0; j < count; j++) { double e = fabs((double)a[i].v[j] - b[i].v[j]); if (!(e <= d)) d = e; }
    }
    return d;
}
static int gpu_timing(int crops, int size, bool large) {
    volatile int code = 0;
    Guard g;
    log_to_file("buddy_gpu_timing.txt");
    if (TRY(&g)) {
        enum { REPEATS = 3 };
        const int N = crops, SIZE = size;
        static const char *const kinds[] = { "batch norm", "convolution", "add", "concat", "max pool", "up 2x", "bilinear 2x", "mean", "linear", "add vector" };
        cuda_enable(true);
        if (!cuda_start()) fail("no NVIDIA graphics card can be used: %s", cuda_problem());
        log_line("gpu timing on %s", cuda_name());
        Weights *w = weights_load(find_weights(bud_model_file("DIC_DAPI_only"), NULL, NULL));
        Net *net = net_bud(w, "bud");
        weights_free(w);
        int ci = net->channels[0];
        size_t count = (size_t)N * SIZE * SIZE * (size_t)ci;
        float *in = NEW_RAW(float, count);
        u32 seed = 7;
        for (size_t i = 0; i < count; i++) { seed = seed * 1664525u + 1013904223u; in[i] = (float)(seed >> 8) / 16777216.f; }
        Map cpu[4], card[4];
        double tic = now();
        nn_run_cpu(net, in, N, SIZE, SIZE, cpu);
        log_line("processor: %.2f s for %d crops of %d x %d", now() - tic, N, SIZE, SIZE);
        double *per_op = NEW(double, net->n + 1);
        if (!cuda_run(net, in, N, SIZE, SIZE, card)) fail("the card did not run the network: %s", cuda_problem());     /* weights to the card, kernels compiled */
        for (int i = 0; i < net->n_out; i++) mem_free(card[i].v);
        /* Launch sizes from small to large. A size is only tried when, going by the longest launch of the size before,
           no launch will take more than half a second: Windows resets the graphics driver after 2 seconds. */
        static const int works[] = { 27, 30, 32, 34 };
        int sizes = large ? 4 : 3;
        double best = 1e30;
        int best_v = 0, best_w = 0;
        for (int v = 0; v < (large ? cuda_conv_variants() : 2); v++) {       /* the 16-channel variants are several times slower (RTX 3070): only with --large-launches */
            double longest = 0;
            for (int k = 0; k < sizes; k++) {
                if (k && longest * (double)(1 << (works[k] - works[k - 1])) > .5) {
                    log_line("card, %-32s launches of 2^%d and larger: not tried (a launch of 2^%d took %.3f s)", cuda_conv_name(v), works[k], works[k - 1], longest);
                    break;
                }
                cuda_measure(v, works[k], per_op);
                if (!cuda_run(net, in, N, SIZE, SIZE, card)) fail("the card stopped: %s", cuda_problem());
                double diff = largest_difference(card, cpu, net->n_out), fastest = 1e30;
                for (int i = 0; i < net->n_out; i++) mem_free(card[i].v);
                longest = cuda_measure(v, works[k], NULL);
                for (int r = 0; r < REPEATS; r++) {
                    tic = now();
                    if (!cuda_run(net, in, N, SIZE, SIZE, card)) fail("the card stopped: %s", cuda_problem());
                    fastest = MIN(fastest, now() - tic);
                    for (int i = 0; i < net->n_out; i++) mem_free(card[i].v);
                }
                log_line("card, %-32s launches of 2^%d: %6.3f s   (longest launch %.3f s, largest difference from the processor %.2g)", cuda_conv_name(v), works[k], fastest, longest, diff);
                if (fastest < best) { best = fastest; best_v = v; best_w = works[k]; }
            }
        }
        log_line("fastest: %s, launches of 2^%d: %.3f s for %d crops", cuda_conv_name(best_v), best_w, best, N);
        memset(per_op, 0, sizeof(double) * (size_t)(net->n + 1));
        cuda_measure(best_v, best_w, per_op);
        if (!cuda_run(net, in, N, SIZE, SIZE, card)) fail("the card stopped: %s", cuda_problem());
        cuda_measure(0, -1, NULL);
        double by_kind[COUNT(kinds)] = {0}, all = 0;
        for (int i = 0; i < net->n; i++) { by_kind[net->v[i].kind] += per_op[i]; all += per_op[i]; }
        for (int i = 0; i < COUNT(kinds); i++) if (by_kind[i] > 0) log_line("  %-12s %6.3f s  %3.0f %%", kinds[i], by_kind[i], 100 * by_kind[i] / all);
        log_line("the 8 slowest operations (of %d):", net->n);
        for (int top = 0; top < 8; top++) {
            int at = 0;
            for (int i = 1; i < net->n; i++) if (per_op[i] > per_op[at]) at = i;
            const Op *o = &net->v[at];
            log_line("  operation %3d: %-12s %d x %d, %4d -> %4d channels, stride %d: %.3f s", at, kinds[o->kind], o->k, o->k, o->ci, o->co, o->stride, per_op[at]);
            per_op[at] = -1;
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
        else if (str_eq(a, "--models") && v) { models_folders(v, NULL); i++; }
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
    bool timing = false, large = false;                      /* --large-launches: also launches of 2^34 */
    for (int i = 1; i < argc; i++) if (str_eq(argv[i], "--large-launches")) large = true;
    int crops = 16, size = 192;                              /* --gpu-timing [crops size]: smaller for a quick check */
    for (int i = 1; i < argc; i++) if (str_eq(argv[i], "--gpu-timing")) {
        timing = true;
        if (i + 2 < argc && atoi(argv[i + 1]) > 0 && atoi(argv[i + 2]) >= 32) { crops = atoi(argv[i + 1]); size = atoi(argv[i + 2]) / 32 * 32; }
    }
    if (!cfg && !timing) return -1;
#ifdef _WIN32
    /* a program without a console window: show the text in the console it was started from, when there is one */
    if (AttachConsole(ATTACH_PARENT_PROCESS)) { freopen("CONOUT$", "w", stderr); freopen("CONOUT$", "w", stdout); }
#endif
    if (timing) return gpu_timing(crops, size, large);
    static const char *const names[] = { "read", "segment", "spots", "reassign" };
    int first = -1, last = -1;
    if (!step_name || str_eq(step_name, "all")) { first = 0; last = 2; }
    else for (int i = 0; i < 4; i++) if (str_eq(step_name, names[i]) || (step_name[0] == '1' + i && !step_name[1] && i < 3) || (i == 3 && str_eq(step_name, "5"))) first = last = i;
    if (first < 0) { fprintf(stderr, "buddy: --step must be read, segment, spots, reassign or all\n"); return 2; }
    return run_steps(cfg, inputdir, outputdir, log, overwrite, first, last);
}
