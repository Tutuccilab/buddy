/* engine.c - the computations of engine.h: the pipeline steps in a thread of their own (pipeline.c does the work) and the
   stages of the spot tuning panel (spots.c). The parts of engine.h that only need files are in engine_files.c. */
#include <math.h>
#include "engine.h"
#include "pipeline.h"
#include "spots.h"
#include "glint.h"
#include "cuda.h"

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
void engine_models_folders(const char *chosen, const char *worked) { models_folders(chosen, worked); }
const char *engine_models_found_in(void) { return models_found_in(); }
EngineGlint engine_glint(const Arr *stacks, int n, int target, const char *network_file) {
    static Glint *net;
    static char *net_file;
    if (n < 1 || target < 0 || target >= n) fail("Read an image first.");
    if (n > 8) fail("Glint: at most 8 spot channels");
    for (int k = 0; k < n; k++) {
        if (!stacks[k].p || stacks[k].d < 2) fail("Glint needs the z-stacks of the spot channels: read an image first.");
        if (stacks[k].d != stacks[0].d || stacks[k].h != stacks[0].h || stacks[k].w != stacks[0].w) fail("Glint: the spot channels do not have the same size.");
    }
    char *file = network_file && *network_file ? str_dup(network_file) : find_weights(GLINT_FILE, NULL, NULL);
    if (!file_exists(file)) fail("The model file %s was not found.", file);
    if (!net || !str_eq(net_file, file)) {
        glint_free(net);
        net = NULL;
        net = glint_load(file);
        net_file = file;
    }
    glint_use_card(cuda_start());
    Arr norm[8];
    for (int k = 0; k < n; k++) {
        bool copied;
        Arr s = as_u16(stacks[k], &copied);
        norm[k] = glint_normalise(s);
        if (copied) arr_free(&s);
        check_cancel();
    }
    GlintPeaks found = glint_candidates(net, norm, n, target, NULL, NULL);
    glint_rest();
    for (int k = 0; k < n; k++) arr_free(&norm[k]);
    EngineGlint out = {0};
    out.cut = glint_valley(&found, NULL, stacks[0].h, stacks[0].w, &out.candidates);
    out.no_valley = out.cut == GLINT_NO_VALLEY;
    out.on_card = found.tiles_card > 0;
    out.spots = glint_spots(&found, out.cut, stacks[0].d, stacks[0].h, stacks[0].w);
    mem_free(found.v);
    return out;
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
