/* check_glint.c - runs Glint on one image, for comparison with the Python package (compare_glint.py):
       check_glint network.pt mask.tif target.tif other.tif ... out_folder
   Writes candidates.txt (z y x score vz vy vx), cut.txt and score.tif.
   With a graphics card, or the emulated one (BUDDY_CUDA_LIB), and "card" as the last word it runs both ways instead and
   prints how far they differ. */
#include <stdio.h>
#include <math.h>
#include "../src/cuda.h"
#include "../src/glint.h"
#include "../src/imgproc.h"

int main(int argc, char **argv) {
    bool card = argc > 5 && !strcmp(argv[argc - 1], "card");
    if (argc < 5) { fprintf(stderr, "check_glint network.pt mask.tif target.tif [other.tif ...] out_folder\n"); return 2; }
    Glint *g = glint_load(argv[1]);
    Arr mask = tiff_read(argv[2]), norm[8];
    int n = argc - 4;
    double t0 = now();
    for (int i = 0; i < n; i++) { Arr s = tiff_read(argv[3 + i]); norm[i] = glint_normalise(s); arr_free(&s); }
    double t1 = now();
    int h = norm[0].h, w = norm[0].w;
    u8 *inside = glint_grow(&mask, h, w, 10), *near = glint_grow(&mask, h, w, 74);
    if (card) {
        if (!cuda_start()) { printf("no card: %s\n", cuda_problem()); return 1; }
        GlintPeaks a = glint_candidates(g, norm, n, 0, near, NULL);
        glint_use_card(true);
        GlintPeaks b = glint_candidates(g, norm, n, 0, near, NULL);
        glint_rest();
        double ca = glint_valley(&a, inside, h, w, NULL), cb = glint_valley(&b, inside, h, w, NULL), worst = 0, moved = 0;
        int same = 0, spots = 0, other = 0, i = 0, j = 0;                          /* both lists are sorted by voxel */
#define KEY(k) (((i64)(k).vz * h + (k).vy) * w + (k).vx)
        while (i < a.n || j < b.n) {
            i64 p = i < a.n ? KEY(a.v[i]) : INT64_MAX, q = j < b.n ? KEY(b.v[j]) : INT64_MAX;
            if (p == q) {
                const GlintPeak *u = &a.v[i++], *v = &b.v[j++];
                same++;
                worst = fmax(worst, fabs((double)u->score - v->score));
                moved = fmax(moved, fmax(fabs(u->z - v->z), fmax(fabs(u->y - v->y), fabs(u->x - v->x))));
                bool in = u->score >= ca;
                spots += in;
                if (in != (v->score >= cb) || (in && (round_even(u->z) != round_even(v->z) || round_even(u->y) != round_even(v->y) || round_even(u->x) != round_even(v->x)))) other++;
            } else if (p < q) { if (a.v[i++].score >= ca) other++; } else if (b.v[j++].score >= cb) other++;
        }
        printf("%d tiles, %d on the card; candidates %d and %d, %d the same voxel; largest difference: score %.1e, position %.1e px; cut %.3f and %.3f; %d spots, %d differ\n",
               b.tiles_run, b.tiles_card, a.n, b.n, same, worst, moved, ca, cb, spots, other);
        return other || ca != cb;
    }
    Arr score = {0};
    GlintPeaks p = glint_candidates(g, norm, n, 0, near, &score);
    double t2 = now();
    for (size_t i = 0; i < arr_count(score); i++) ((float *)score.p)[i] = 1.0f / (1.0f + expf(-((float *)score.p)[i]));
    int count;
    double cut = glint_valley(&p, inside, h, w, &count);
    Buf b = {0};
    for (int i = 0; i < p.n; i++) buf_fmt(&b, "%.6f %.6f %.6f %.7f %d %d %d\n", p.v[i].z, p.v[i].y, p.v[i].x, p.v[i].score, p.v[i].vz, p.v[i].vy, p.v[i].vx);
    const char *out = argv[argc - 1];
    file_write(path_join(out, "candidates.txt"), b.v ? b.v : "", b.n);
    char *t = str_fmt("%.3f %d\n", cut, count);
    file_write(path_join(out, "cut.txt"), t, strlen(t));
    tiff_write(path_join(out, "score.tif"), score, NULL);
    printf("normalise %.2f s, network + candidates %.2f s (%d of %d tiles), %d candidates, cut %.3f\n", t1 - t0, t2 - t1, p.tiles_run, p.tiles, p.n, cut);
    return 0;
}
