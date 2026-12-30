/* check_intro.c - draws frames of the start-up animation without a window, and measures how long they take.
   gcc -std=gnu11 -O2 -o check_intro tests/check_intro.c src/intro.c src/intro_data.c src/base.c src/deflate.c -lm -lpthread
   ./check_intro dive 1200 750 out 0.8 1.2 2.0      writes out_0.80.ppm, ...
   ./check_intro all 2560 1440                      only times every film, 20 frames for each second */
#include <stdio.h>
#include <stdlib.h>
#include "../src/intro.h"
int main(int argc, char **argv) {
    if (argc < 4) { printf("check_intro film|all width height [name times...]\n"); return 1; }
    int w = atoi(argv[2]), h = atoi(argv[3]);
    u32 *p = malloc(4 * (size_t)w * (size_t)h);
    double t0 = now();
    intro_render(0, 0, p, w, h, 1);
    double first = now() - t0;
    for (int k = 0; k < INTRO_KINDS; k++) {
        if (!str_eq(argv[1], "all") && !str_eq(argv[1], intro_names[k])) continue;
        if (argc <= 5) {
            double worst = 0, at = 0, sum = 0; int n = 0;
            for (double t = 0; t < intro_length(k); t += .05, n++) {
                double a = now();
                intro_render(k, t, p, w, h, 1);
                a = now() - a; sum += a;
                if (a > worst) { worst = a; at = t; }
            }
            printf("%s: %.1f ms for a frame, at most %.1f (at %.2f s); first frame with unpacking %.0f ms\n", intro_names[k], 1000 * sum / n, 1000 * worst, at, 1000 * first);
        }
        for (int i = 5; i < argc; i++) {
            intro_render(k, atof(argv[i]), p, w, h, 1);
            char name[1024];
            snprintf(name, sizeof name, "%s_%05.2f.ppm", argv[4], atof(argv[i]));
            FILE *f = fopen(name, "wb");
            if (!f) return 1;
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int j = 0; j < w * h; j++) { u8 c[3] = { (u8)(p[j] >> 16), (u8)(p[j] >> 8), (u8)p[j] }; fwrite(c, 1, 3, f); }
            fclose(f);
        }
    }
    return 0;
}
