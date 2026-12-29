/* check_glint.c - runs Glint on one image, for comparison with the Python package (compare_glint.py):
       check_glint network.pt mask.tif target.tif other.tif ... out_folder
   Writes candidates.txt (z y x score vz vy vx), cut.txt and score.tif. */
#include <stdio.h>
#include "../src/glint.h"

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "check_glint network.pt mask.tif target.tif [other.tif ...] out_folder\n"); return 2; }
    Glint *g = glint_load(argv[1]);
    Arr mask = tiff_read(argv[2]), norm[8];
    int n = argc - 4;
    double t0 = now();
    for (int i = 0; i < n; i++) { Arr s = tiff_read(argv[3 + i]); norm[i] = glint_normalise(s); arr_free(&s); }
    double t1 = now();
    int h = norm[0].h, w = norm[0].w;
    u8 *inside = glint_grow(&mask, h, w, 10), *near = glint_grow(&mask, h, w, 74);
    Arr score;
    GlintPeaks p = glint_candidates(g, norm, n, 0, near, &score);
    double t2 = now();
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
