/* engine_stub.c - PLACEHOLDERS for the computations of engine.h, until the real engine (pipeline.c and the analysis
   files) is linked instead. Every function here fails with a message that says so; the window shows it in a dialog.
   The parts of engine.h that only need files are real and live in engine_files.c - keep that file.

   To try the progress bar, the time estimate, the log and "Stop after this image" without the engine, start the
   program with BUDDY_ENGINE_DEMO=1: a step then only waits a little per image and changes no file. */
#include <stdio.h>
#include <stdlib.h>
#include "engine.h"

#define NOT_YET "is not available yet in this build (the analysis engine is not linked: engine_stub.c)"

static const char *const STEP_LABEL[] = { "Read", "Segment", "Spots", "Reassign" };
static const char *const STEP_TITLE[] = { "Read", "Segment", "Spots + buds + counts", "Reassign spots" };

/* ---- the time estimate of the napari panel (_pipeline_widget.Estimate): kept here so the real engine can use it ---- */
typedef struct { int left; double prior, sum; int n; } Phase;
typedef struct { Phase phase[2]; int phases, total, done; double last; } Estimate;
static void format_seconds(char out[32], double s) {
    if (s < 60) snprintf(out, 32, "%d s", MAX(1, (int)(s + 0.5)));
    else if (s < 3600) snprintf(out, 32, "%d min", (int)(s / 60 + 0.5));
    else snprintf(out, 32, "%.1f h", s / 3600);
}
static void estimate_done(Estimate *e, int phase) {
    double t = now();
    e->phase[phase].sum += t - e->last; e->phase[phase].n++; e->phase[phase].left--;
    e->done++; e->last = t;
}
static double estimate_left(const Estimate *e) {              /* < 0: not known */
    double total = 0;
    for (int i = 0; i < e->phases; i++) {
        const Phase *p = &e->phase[i];
        if (p->left <= 0) continue;
        double weight = p->prior > 0 ? 2 : 0;                  /* the prior counts as two images */
        if (p->n + weight == 0) return -1;
        total += p->left * (p->prior * weight + p->sum) / (weight + p->n);
    }
    return total;
}
static void estimate_text(const Estimate *e, const char *label, char *out, size_t cap) {
    double left = estimate_left(e);
    char t[32];
    format_seconds(t, left);
    if (left < 0) snprintf(out, cap, "%s: %d/%d \xc2\xb7 estimating...", label, e->done, e->total);
    else if (left < 1) snprintf(out, cap, "%s: %d/%d \xc2\xb7 almost done", label, e->done, e->total);
    else snprintf(out, cap, "%s: %d/%d \xc2\xb7 about %s left", label, e->done, e->total, t);
}

static struct { volatile int running, stop; EngineStep step; int todo; EngineNotify notify; void *user; } run;

static void demo_thread(void *arg) {
    (void)arg;
    EngineStep step = run.step;
    Estimate e = { { { run.todo, 1.2, 0, 0 } }, 1, run.todo, 0, now() };
    char text[256];
    double started = now();
    EngineEvent ev = { ENGINE_STATUS, step, 0, run.todo, 0, -1, text };
    snprintf(text, sizeof text, "%s: %d image(s) (demo: nothing is computed)", STEP_LABEL[step], run.todo);
    run.notify(&ev, run.user);
    log_line("%s", text);
    ev.kind = ENGINE_PROGRESS; ev.seconds_left = estimate_left(&e);
    estimate_text(&e, STEP_LABEL[step], text, sizeof text);
    run.notify(&ev, run.user);
    int done = 0;
    for (int i = 0; i < run.todo && !run.stop && !cancel_requested; i++) {
        static const char *const what[] = { "reading the stacks", "working", "writing the results" };
        for (int k = 0; k < 3; k++) {
            ev.kind = ENGINE_DETAIL;
            snprintf(text, sizeof text, "image %d: %s", i + 1, what[k]);
            run.notify(&ev, run.user);
            sleep_ms(250 + 60 * (i % 3));
        }
        log_line("..image %d of %d done (demo)", i + 1, run.todo);
        estimate_done(&e, 0);
        done++;
        ev.kind = ENGINE_PROGRESS; ev.done = e.done; ev.seconds_left = estimate_left(&e);
        estimate_text(&e, STEP_LABEL[step], text, sizeof text);
        run.notify(&ev, run.user);
    }
    char t[32];
    format_seconds(t, now() - started);
    snprintf(text, sizeof text, "%s: %d of %d image(s) done in %s%s", STEP_TITLE[step], done, run.todo, t, run.stop && done < run.todo ? " - stopped" : "");
    log_line("%s", text);
    ev.kind = ENGINE_FINISHED; ev.done = done;
    run.running = 0;
    run.notify(&ev, run.user);
}

void engine_start(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite, EngineNotify notify, void *user) {
    if (run.running) fail("A step is running already.");
    if (!getenv("BUDDY_ENGINE_DEMO"))
        fail("Step %d (%s) %s.\n\nOpening processed images, correcting buds and editing the config work already.", (int)step + (step == STEP_REASSIGN ? 2 : 1), STEP_TITLE[step], NOT_YET);
    EnginePlan plan = engine_plan(cfg_file, inputdir, outputdir, step);
    run.todo = plan.n_new + (overwrite ? plan.n_changed : 0);
    mem_free(plan.text);
    run.step = step; run.notify = notify; run.user = user; run.stop = 0; run.running = 1;
    thread_start(demo_thread, NULL);
}
void engine_stop_after_image(void) { run.stop = 1; }
bool engine_running(void) { return run.running; }

Arr engine_filter(Arr stack, const double sigma[3]) {
    (void)stack; (void)sigma;
    fail("The background filter " NOT_YET ".");
}
EngineDetect engine_detect(Arr stack, const double scale_nm[3], const double radius_nm[3], EngineLook *look) {
    (void)stack; (void)scale_nm; (void)radius_nm; (void)look;
    fail("Spot detection " NOT_YET ".");
}
EngineLook *engine_look_new(int h, int w, bool glint) { (void)h; (void)w; (void)glint; return NULL; }
void engine_look_release(EngineLook *k) { (void)k; }
void engine_land_release(EngineLand *k) { (void)k; }
void engine_models_folders(const char *chosen, const char *worked) { (void)chosen; (void)worked; }
const char *engine_models_found_in(void) { return ""; }
EngineGlint engine_glint(const Arr *stacks, int n, int target, const char *network_file, EngineLook *look) {
    (void)look; (void)stacks; (void)n; (void)target; (void)network_file;
    fail("Glint " NOT_YET ".");
}
EngineDecompose engine_decompose(Arr stack, Table spots, const double scale_nm[3], const double radius_nm[3], double alpha, double beta, double gamma, bool want_land) {
    (void)want_land; (void)stack; (void)spots; (void)scale_nm; (void)radius_nm; (void)alpha; (void)beta; (void)gamma;
    fail("The decomposition of dense regions " NOT_YET ".");
}
