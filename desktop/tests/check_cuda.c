/* check_cuda - tests cuda.c without a graphics card, against the emulated driver of tests/cuda_emu.c (Linux only).

     BUDDY_CUDA_LIB=./libcuda_emu.so check_cuda <test> omni|bud weights [input.f32 n h w [out_prefix]]

   Without an input file the input is 3 random images of 24 x 40. Tests:
     start                  only cuda_start: prints what it says (use with the CUDA_EMU_... variables)
     net                    the network on the processor and on the emulated card: largest difference
     fault <name> <n> <code> <on|off>   the n-th call of a driver function fails: same results, card on or off afterwards
     memory                 a card with little memory: the batch is split; with too little: the processor, card stays on
     threads                several threads at once
     cancel                 stopping in the middle */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/cuda.h"

static void (*emu_fail)(const char *, long, int);
static void (*emu_counts)(long long *, long long *, long long *, long long *, long long *, long long *);
static void (*emu_limit)(long long);
static int lines, bad;
static void count_line(const char *line) { (void)line; lines++; }
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAILED: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static Net *net; static float *x; static int n, h, w;
static size_t map_size(const Map *m) { return (size_t)m->n * m->h * m->w * m->c; }
static double compare(const Map *a, const Map *b, int count, double *top) {
    double d = 0;
    *top = 0;
    for (int i = 0; i < count; i++) {
        if (map_size(&a[i]) != map_size(&b[i])) return 1e30;
        for (size_t j = 0; j < map_size(&a[i]); j++) { double e = fabs((double)a[i].v[j] - b[i].v[j]); if (!(e <= 1e9)) e = 1e30; d = MAX(d, e); *top = MAX(*top, fabs((double)b[i].v[j])); }
    }
    return d;
}
static void free_maps(Map *m) { for (int i = 0; i < net->n_out; i++) { mem_free(m[i].v); m[i].v = NULL; } }
static long long live(void) { long long v; emu_counts(&v, NULL, NULL, NULL, NULL, NULL); return v; }
static long long weights_on_card(void) { long long c = 0; for (int i = 0; i < net->n; i++) c += (net->v[i].gpu[0] != 0) + (net->v[i].gpu[1] != 0); return c; }

static Map ref[4];
typedef struct { int runs; double worst; volatile int done; } Job;
static void job(void *arg) {
    Job *j = arg;
    for (int r = 0; r < j->runs; r++) { Map o[4]; double top; nn_run(net, x, n, h, w, o); j->worst = MAX(j->worst, compare(o, ref, net->n_out, &top)); free_maps(o); }
    j->done = 1;
}
int main(int c, char **v) {
    if (c < 4) return 2;
    const char *test = v[1], *lib = getenv("BUDDY_CUDA_LIB");
    int a = 2;
    const char *f_name = NULL; long f_n = 0; int f_code = 0; bool f_on = false;
    if (str_eq(test, "fault")) { if (c < 8) return 2; f_name = v[2]; f_n = atol(v[3]); f_code = atoi(v[4]); f_on = str_eq(v[5], "on"); a = 6; }
    void *l = lib ? dlopen(lib, RTLD_NOW) : NULL;
    if (l) { emu_fail = dlsym(l, "emu_fail"); emu_counts = dlsym(l, "emu_counts"); emu_limit = dlsym(l, "emu_limit"); }
    log_hook = count_line;
    cuda_enable(true);
    bool started = cuda_start();
    printf("cuda_start %d, on %d, name \"%s\", problem \"%s\", log lines %d\n", started, cuda_on(), cuda_name(), cuda_problem(), lines);
    if (str_eq(test, "start")) { if (emu_counts) { long long lv, leaked, wrong; emu_counts(&lv, NULL, NULL, &leaked, &wrong, NULL); printf("allocations left %lld, left at the end of the context %lld, wrong calls %lld\n", lv, leaked, wrong); } return 0; }
    if (!started || !emu_counts) { printf("FAILED: no emulated card\n"); return 1; }
    Weights *wt = weights_load(v[a + 1]);
    net = v[a][0] == 'o' ? net_omnipose(wt, "omni") : net_bud(wt, "bud");
    int ch = net->channels[0];
    if (c > a + 5) {
        n = atoi(v[a + 3]); h = atoi(v[a + 4]); w = atoi(v[a + 5]);
        size_t bytes; float *in = (float *)file_read(v[a + 2], &bytes);
        if (bytes < (size_t)n * ch * h * w * 4) fail("input too short");
        x = NEW(float, (size_t)n * h * w * ch);
        for (int i = 0; i < n; i++) for (int k = 0; k < ch; k++) for (int p = 0; p < h * w; p++) x[((size_t)i * h * w + p) * ch + k] = in[((size_t)i * ch + k) * h * w + p];
    } else {
        n = 3; h = 24; w = 40;
        x = NEW(float, (size_t)n * h * w * ch);
        u32 s = 7;
        for (size_t i = 0; i < (size_t)n * h * w * ch; i++) { s = s * 1664525u + 1013904223u; x[i] = (float)(s >> 8) / 16777216.f; }
    }
    double t = now(), top = 0, d = 0;
    nn_run_cpu(net, x, n, h, w, ref);
    double t_cpu = now() - t;
    Map o[4] = {{0}};
    long long lv, bytes, peak, leaked, wrong, launches;
    lines = 0;

    if (str_eq(test, "net")) {
        t = now();
        bool ok = cuda_run(net, x, n, h, w, o);
        double t_gpu = now() - t;
        CHECK(ok, "cuda_run returned false: %s", cuda_problem());
        if (ok) {
            for (int i = 0; i < net->n_out; i++) {
                d = compare(&o[i], &ref[i], 1, &top);
                printf("%s output %d (%d x %d x %d x %d): largest difference card - processor %.3g, largest value %.3g\n", net->name, i, o[i].n, o[i].h, o[i].w, o[i].c, d, top);
                CHECK(d <= 1e-4 * (1 + top), "too different");
                if (c > a + 6) { char f[300]; snprintf(f, sizeof f, "%s%d", v[a + 6], i); file_write(f, o[i].v, map_size(&o[i]) * 4); }
            }
            emu_counts(&lv, &bytes, &peak, &leaked, &wrong, &launches);
            printf("processor %.2f s, emulated card %.2f s, %lld launches, most memory on the card %.1f MB, of that weights %.1f MB\n", t_cpu, t_gpu, launches, peak / 1e6, bytes / 1e6);
            CHECK(lv == weights_on_card(), "%lld allocations on the card, %lld weights", lv, weights_on_card());
            CHECK(wrong == 0, "%lld wrong calls of the driver", wrong);
            free_maps(o);
        }
    } else if (str_eq(test, "fault")) {
        emu_fail(f_name, f_n, f_code);
        nn_run(net, x, n, h, w, o);
        emu_fail("", 0, 0);
        d = compare(o, ref, net->n_out, &top);
        emu_counts(&lv, NULL, NULL, &leaked, &wrong, NULL);
        printf("fault %s #%ld -> %d: on %d, difference %.3g, log lines %d, allocations left %lld, left at the end of the context %lld, problem \"%s\"\n", f_name, f_n, f_code, cuda_on(), d, lines, lv, leaked, cuda_problem());
        CHECK(d <= 1e-4 * (1 + top), "wrong results after the fault");
        CHECK(cuda_on() == f_on, "card should be %s", f_on ? "on" : "off");
        CHECK(lines == (f_on ? 0 : 1), "%d log lines", lines);
        CHECK(lv == (f_on ? weights_on_card() : 0), "%lld allocations left", lv);
        free_maps(o);
        nn_run(net, x, n, h, w, o);                                /* and once more */
        d = compare(o, ref, net->n_out, &top);
        CHECK(d <= 1e-4 * (1 + top), "wrong results in the run after the fault");
        CHECK(lines == (f_on ? 0 : 1), "%d log lines after the second run", lines);
        free_maps(o);
    } else if (str_eq(test, "memory")) {
        CHECK(cuda_run(net, x, n, h, w, o), "first run"); free_maps(o);
        emu_counts(&lv, &bytes, &peak, NULL, NULL, NULL);
        long long one = (peak - bytes + n - 1) / n;                /* about what one image needs */
        printf("weights %.2f MB, %d images need %.2f MB more\n", bytes / 1e6, n, (peak - bytes) / 1e6);
        emu_limit(bytes + one * 3 / 2);                            /* room for one image, not for two */
        CHECK(cuda_run(net, x, n, h, w, o), "run with little memory: %s", cuda_problem());
        if (o[0].v) { d = compare(o, ref, net->n_out, &top); CHECK(d <= 1e-4 * (1 + top), "wrong results with little memory"); free_maps(o); }
        emu_counts(&lv, NULL, &peak, NULL, NULL, NULL);
        printf("limit %.2f MB: most used %.2f MB, card on %d, difference %.3g, log lines %d\n", (bytes + one * 3 / 2) / 1e6, peak / 1e6, cuda_on(), d, lines);
        CHECK(cuda_on() && lines == 0 && lv == weights_on_card(), "state after the run with little memory");
        emu_limit(bytes + one / 3);                                /* not even one image */
        bool ok = cuda_run(net, x, n, h, w, o);
        CHECK(!ok && cuda_on() && lines == 1 && !o[0].v && live() == weights_on_card(), "too little memory: ok %d on %d lines %d", ok, cuda_on(), lines);
        ok = cuda_run(net, x, n, h, w, o);
        CHECK(!ok && lines == 1, "too little memory, second time: lines %d", lines);
        printf("limit %.2f MB: cuda_run %d, card on %d, log lines %d\n", (bytes + one / 3) / 1e6, ok, cuda_on(), lines);
        emu_limit((long long)8 << 30);
        emu_fail("cuMemAlloc_v2", 9, 2);                           /* the card full for a moment (another program) */
        CHECK(cuda_run(net, x, n, h, w, o) && cuda_on(), "run with a single out-of-memory");
        if (o[0].v) { d = compare(o, ref, net->n_out, &top); CHECK(d <= 1e-4 * (1 + top), "wrong results after out-of-memory"); free_maps(o); }
        printf("one out-of-memory in the middle: card on %d, difference %.3g\n", cuda_on(), d);
        CHECK(live() == weights_on_card(), "allocations left");
    } else if (str_eq(test, "threads")) {
        Job jobs[4] = {{0}};
        for (int i = 0; i < 4; i++) { jobs[i].runs = 3; thread_start(job, &jobs[i]); }
        for (int i = 0; i < 4; i++) { while (!jobs[i].done) sleep_ms(5); CHECK(jobs[i].worst <= 1e-3, "thread %d: difference %.3g", i, jobs[i].worst); }
        emu_counts(&lv, NULL, NULL, NULL, &wrong, &launches);
        printf("4 threads x 3 runs: card on %d, wrong calls %lld, launches %lld, log lines %d\n", cuda_on(), wrong, launches, lines);
        CHECK(cuda_on() && wrong == 0 && lines == 0 && lv == weights_on_card(), "state after the threads");
    } else if (str_eq(test, "cancel")) {
        Guard g;
        CHECK(cuda_run(net, x, n, h, w, o), "first run"); free_maps(o);
        cancel_requested = 1;
        if (TRY(&g)) { nn_run(net, x, n, h, w, o); guard_ok(&g); CHECK(false, "not stopped"); }
        else printf("stopped with \"%s\", card on %d, allocations %lld (weights %lld)\n", g.message, cuda_on(), live(), weights_on_card());
        cancel_requested = 0;
        CHECK(cuda_on() && live() == weights_on_card() && lines == 0, "state after stopping");
        CHECK(cuda_run(net, x, n, h, w, o), "run after stopping");
        if (o[0].v) { d = compare(o, ref, net->n_out, &top); CHECK(d <= 1e-4 * (1 + top), "wrong results after stopping"); free_maps(o); }
    } else return 2;

    emu_counts(NULL, NULL, NULL, NULL, &wrong, NULL);
    CHECK(wrong == 0, "%lld wrong calls of the driver", wrong);
    net_free(net);
    CHECK(live() == 0, "%lld allocations left after net_free", live());
    for (int i = 0; i < 4; i++) mem_free(ref[i].v);
    mem_free(x); weights_free(wt);
    printf("%s\n", bad ? "FAILED" : "passed");
    return bad != 0;
}
