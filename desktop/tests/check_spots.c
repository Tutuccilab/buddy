/* check_spots.c - runs the stages of spot detection, the decomposition of dense regions and the alignment on files
   and writes every result, so that tests/compare_spots.py can compare them with the Python version.

     check_spots rng                                      random numbers (NumPy sequences)
     check_spots filter in.raw d h w sz sy sx oz oy ox reflect|nearest out.raw     gaussian filter of raw doubles
     check_spots run stack.tif outdir [scale=200,65,65] [radius=880,120,120] [sigma=0.75,2.3,2.3]
                     [threshold=50|auto] [focus=0,1000] [alpha=0.5] [beta=2] [gamma=1] [seed=0]
     check_spots focus stack.tif masks.tif [patch_h patch_w]
     check_spots align masks.tif dic.tif|- outdir spots.npy [more spots.npy ..]                              */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "../src/spots.h"
#include "../src/align.h"

static void three(const char *text, double out[3])
{
    if (sscanf(text, "%lf,%lf,%lf", &out[0], &out[1], &out[2]) != 3) fail("expected three numbers z,y,x: %s", text);
}

static void check_rng(void)
{
    Mt m;
    mt_seed(&m, 0);
    for (int n = 1; n <= 3000; n = n * 3 + 1) {
        int *v = NEW(int, n);
        for (int i = 0; i < n; i++) v[i] = i;
        mt_shuffle(&m, v, n);
        for (int i = 0; i < n; i++) printf("%d ", v[i]);
        printf("\n");
    }
    static const u64 seeds[3] = { 0, 1, 0x123456789abcdefull };
    for (int s = 0; s < 3; s++) {
        Pcg p;
        pcg_seed(&p, seeds[s]);
        for (int i = 0; i < 2000; i++) printf("%lld ", (long long)pcg_integers(&p, -200, 201));
        long long a = pcg_integers(&p, 0, 1ll << 40), b = pcg_integers(&p, -5, 4294967291ll), c = pcg_integers(&p, 3, 4);
        printf("\n%lld %lld %lld %llu\n", a, b, c, (unsigned long long)pcg_next64(&p));
    }
}

static void check_filter(char **v)
{
    int d = atoi(v[1]), h = atoi(v[2]), w = atoi(v[3]), order[3] = { atoi(v[7]), atoi(v[8]), atoi(v[9]) };
    double sigma[3] = { atof(v[4]), atof(v[5]), atof(v[6]) };
    size_t n = 0, count = (size_t)d * (size_t)h * (size_t)w;
    double *in = (double *)file_read(v[0], &n), *out = NEW(double, count);
    if (n != count * sizeof(double)) fail("%s: %zu bytes, expected %zu", v[0], n, count * sizeof(double));
    gauss_filter3(in, out, d, h, w, sigma, order, str_eq(v[10], "nearest") ? EDGE_NEAREST : EDGE_REFLECT);
    file_write(v[11], out, n);
}

static void check_run(int c, char **v)
{
    const char *dir = v[1];
    SpotSettings s = spot_defaults();
    three("200,65,65", s.scale); three("880,120,120", s.spot_radius); three("0.75,2.3,2.3", s.sigma);
    int ifx_1 = 0, ifx_2 = 1000000;
    s.threshold = 50;
    for (int i = 2; i < c; i++) {
        const char *a = v[i];
        if (str_starts(a, "scale=")) three(a + 6, s.scale);
        else if (str_starts(a, "radius=")) three(a + 7, s.spot_radius);
        else if (str_starts(a, "sigma=")) three(a + 6, s.sigma);
        else if (str_starts(a, "threshold=")) s.threshold = str_eq(a + 10, "auto") ? NAN : atof(a + 10);
        else if (str_starts(a, "focus=")) { if (sscanf(a + 6, "%d,%d", &ifx_1, &ifx_2) != 2) fail("focus=first,last"); }
        else if (str_starts(a, "alpha=")) s.alpha = atof(a + 6);
        else if (str_starts(a, "beta=")) s.beta = atof(a + 5);
        else if (str_starts(a, "gamma=")) s.gamma = atof(a + 6);
        else if (str_starts(a, "seed=")) s.seed = (u32)strtoul(a + 5, NULL, 10);
        else fail("unknown setting %s", a);
    }
    make_dirs(dir);
    Buf info = {0};
    double t0 = now(), t;
    Arr stack = tiff_read(v[0]);
    buf_fmt(&info, "time_read %.3f\n", now() - t0);

    t = now();
    Arr filtered = remove_background(stack, s.sigma);
    buf_fmt(&info, "time_filter %.3f\n", now() - t);
    tiff_write(path_join(dir, "filtered.tif"), filtered, NULL);

    /* the stages one by one, as the tuning panel shows them */
    double px[3];
    spot_radius_px(&s, px);
    t = now();
    Arr lg = log_filter(filtered, px);
    buf_fmt(&info, "time_log %.3f\n", now() - t);
    t = now();
    Arr maxima = local_maxima(lg, px);
    buf_fmt(&info, "time_maxima %.3f\n", now() - t);
    tiff_write(path_join(dir, "log.tif"), lg, NULL);
    tiff_write(path_join(dir, "maxima.tif"), maxima, NULL);
    t = now();
    ThresholdCurve curve = threshold_curve(lg, maxima);
    buf_fmt(&info, "time_curve %.3f\n", now() - t);
    Buf text = {0};
    for (int i = 0; i < curve.n; i++) buf_fmt(&text, "%.17g %.17g\n", curve.threshold[i], curve.count[i]);
    file_write(path_join(dir, "curve.txt"), text.v ? text.v : "", text.n);
    buf_fmt(&info, "curve_end %d\ncurve_n %d\ncurve_threshold %.17g\n", curve.end_range, curve.n, curve.chosen);
    t = now();
    Table found = spots_above(lg, maxima, isnan(s.threshold) ? curve.chosen : s.threshold);
    buf_fmt(&info, "time_spots_above %.3f\nspots_all_planes %d\n", now() - t, found.n);

    /* the whole detection and the decomposition, as the pipeline calls them */
    t = now();
    Detection det = detect_spots(stack, filtered, ifx_1, ifx_2, &s, false);
    buf_fmt(&info, "time_detect %.3f\nthreshold %.17g\nspots %d\n", now() - t, det.threshold, det.spots.n);
    npy_write(path_join(dir, "spots.npy"), det.spots);
    t = now();
    Decomposition dec = decompose_spots(stack, det.spots, &s, true);
    buf_fmt(&info, "time_decompose %.3f\ndecomposed %d\nregions %d\nregion_threshold %lld\n", now() - t, dec.spots.n, dec.regions.n, (long long)dec.region_threshold);
    buf_fmt(&info, "fit %.17g %.17g %.17g %.17g %.17g %.17g %.17g\nfit_status %d\nfit_evaluations %d\n", dec.fit.mu[0], dec.fit.mu[1], dec.fit.mu[2],
            dec.fit.sigma_z, dec.fit.sigma_yx, dec.fit.amplitude, dec.fit.background, dec.fit.status, dec.fit.evaluations);
    npy_write(path_join(dir, "decomposed_spots.npy"), dec.spots);
    npy_write(path_join(dir, "dense_regions.npy"), dec.regions);
    tiff_write(path_join(dir, "reference_spot.tif"), dec.reference, NULL);
    tiff_write(path_join(dir, "denoised.tif"), dec.denoised, NULL);
    buf_fmt(&info, "time_total %.3f\n", now() - t0);
    file_write(path_join(dir, "info.txt"), info.v, info.n);
    printf("%s", info.v);
}

static void check_focus(int c, char **v)
{
    Arr stack = tiff_read(v[0]), mask = tiff_read(v[1]);
    int ph = c > 3 ? atoi(v[2]) : 200, pw = c > 3 ? atoi(v[3]) : 200, y, x;
    double t = now();
    densest_patch(mask, ph, pw, &y, &x);
    Focus f = find_focus(stack, y, x, ph, pw);
    printf("patch %d %d\nz_max_focus %d\nifx_1 %d\nifx_2 %d\nat_edge %d\ntime_focus %.3f\n", y, x, f.z_max_focus, f.ifx_1, f.ifx_2, f.at_edge, now() - t);
    for (int i = 0; i < f.n; i++) printf("curve %.17g %.17g\n", f.projected[i], f.smoothed[i]);
}

static void check_align(int c, char **v)
{
    const char *dir = v[2];
    make_dirs(dir);
    Table all = { NULL, 0, 3 };
    for (int i = 3; i < c; i++) {                                 /* the spots of all channels, z y x */
        Table t = npy_read(v[i]);
        if (t.n && t.cols < 3) fail("%s: fewer than 3 columns", v[i]);
        all.v = mem_grow(all.v, sizeof(i64) * 3 * (size_t)all.n, sizeof(i64) * 3 * (size_t)(all.n + t.n));
        for (int k = 0; k < t.n; k++) memcpy(all.v + (size_t)(all.n + k) * 3, t.v + (size_t)k * (size_t)t.cols, sizeof(i64) * 3);
        all.n += t.n;
    }
    AlignFiles f = { v[0], str_eq(v[1], "-") ? NULL : v[1], path_join(dir, "aligned_DIC_masks.tif"), path_join(dir, "aligned_DIC.tif"),
                     path_join(path_join(dir, "corrected"), "DIC_corrected_masks.tif") };
    AlignSettings s = align_defaults();
    Alignment r;
    double t = now();
    if (!align_image(&f, all, NULL, false, &s, &r, NULL, NULL)) { printf("skipped\n"); return; }
    printf("mask_shift %d %d\nspot_shift %d %d\ntarget_shape %d %d\nn_spots %d\ntime_align %.3f\n", r.mask_shift[0], r.mask_shift[1],
           r.spot_shift[0], r.spot_shift[1], r.target_h, r.target_w, r.n_spots, now() - t);
}

int main(int c, char **v)
{
    Guard g;
    if (!TRY(&g)) { fprintf(stderr, "error: %s\n", g.message); return 1; }
    if (c > 1 && str_eq(v[1], "rng")) check_rng();
    else if (c == 14 && str_eq(v[1], "filter")) check_filter(v + 2);
    else if (c > 3 && str_eq(v[1], "run")) check_run(c - 2, v + 2);
    else if (c > 3 && str_eq(v[1], "focus")) check_focus(c - 2, v + 2);
    else if (c > 5 && str_eq(v[1], "align")) check_align(c - 2, v + 2);
    else { fprintf(stderr, "usage: see the top of tests/check_spots.c\n"); return 2; }
    guard_ok(&g);
    return 0;
}
