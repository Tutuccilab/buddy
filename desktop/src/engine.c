/* engine.c - the computations of engine.h: the pipeline steps in a thread of their own (pipeline.c does the work) and the
   stages of the spot tuning panel (spots.c). The parts of engine.h that only need files are in engine_files.c. */
#include <math.h>
#include "engine.h"
#include "pipeline.h"
#include "spots.h"

static struct { volatile int running; PipelineRun run; char *cfg_file, *inputdir, *outputdir; } E;

static void run_thread(void *arg) { (void)arg; pipeline_run(&E.run); }
static EngineNotify user_notify;
static void forward(const EngineEvent *e, void *user) {
    if (e->kind == ENGINE_FINISHED) E.running = 0;
    if (user_notify) user_notify(e, user);
}
void engine_start(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite, EngineNotify notify, void *user) {
    if (E.running) fail("A step is running already.");
    if (!cfg_file || !*cfg_file || !file_exists(cfg_file)) fail("Choose a config file first.");
    mem_free(E.cfg_file); mem_free(E.inputdir); mem_free(E.outputdir);
    E.cfg_file = str_dup(cfg_file);
    E.inputdir = str_dup(inputdir ? inputdir : "");
    E.outputdir = str_dup(outputdir ? outputdir : "");
    user_notify = notify;
    E.run = (PipelineRun){ E.cfg_file, E.inputdir, E.outputdir, step, overwrite, forward, user };
    if (*E.outputdir && dir_exists(E.outputdir)) log_to_file(path_join(E.outputdir, "buddy_log.txt"));
    E.running = 1;
    thread_start(run_thread, NULL);
}
void engine_stop_after_image(void) { pipeline_stop_after_image(); }
bool engine_running(void) { return E.running; }

/* ---- spot tuning ---- */
static Arr as_u16(Arr stack, bool *copied) {
    *copied = stack.type != U16;
    if (!stack.p) fail("Read an image first.");
    return *copied ? arr_to(stack, U16) : stack;
}
Arr engine_filter(Arr stack, const double sigma[3]) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    Arr out = remove_background(s, sigma);
    if (copied) arr_free(&s);
    return out;
}
EngineDetect engine_detect(Arr stack, const double scale_nm[3], const double radius_nm[3]) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    SpotSettings st = spot_defaults();
    for (int i = 0; i < 3; i++) { st.scale[i] = scale_nm[i]; st.spot_radius[i] = radius_nm[i]; }
    double px[3];
    spot_radius_px(&st, px);
    EngineDetect d;
    d.log = log_filter(s, px);
    check_cancel();
    d.maxima = local_maxima(d.log, px);
    if (copied) arr_free(&s);
    return d;
}
EngineDecompose engine_decompose(Arr stack, Table spots, const double scale_nm[3], const double radius_nm[3], double alpha, double beta, double gamma) {
    bool copied;
    Arr s = as_u16(stack, &copied);
    SpotSettings st = spot_defaults();
    for (int i = 0; i < 3; i++) { st.scale[i] = scale_nm[i]; st.spot_radius[i] = radius_nm[i]; }
    st.alpha = alpha; st.beta = beta; st.gamma = gamma;
    Decomposition d = decompose_spots(s, spots, &st, false);
    if (copied) arr_free(&s);
    /* the window wants z, y, x, nb_rna, area of the regions */
    EngineDecompose out = { d.spots, { NULL, d.regions.n, 5 } };
    out.regions.v = NEW(i64, (size_t)d.regions.n * 5 + 1);
    for (int i = 0; i < d.regions.n; i++) memcpy(out.regions.v + (size_t)i * 5, d.regions.v + (size_t)i * (size_t)d.regions.cols, 5 * sizeof(i64));
    mem_free(d.regions.v);
    arr_free(&d.reference);
    return out;
}
