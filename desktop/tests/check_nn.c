/* check_nn omni|bud weights input.f32 n h w out_prefix : runs a network on raw float input (n,c,h,w order) */
#include <stdio.h>
#include <stdlib.h>
#include "../src/cuda.h"
int main(int c, char **v) {
    if (c < 8) return 2;
    if (getenv("BUDDY_GPU")) { cuda_enable(true); printf("cuda %d %s\n", cuda_start(), cuda_problem()); }
    Weights *w = weights_load(v[2]);
    Net *net = v[1][0] == 'o' ? net_omnipose(w, "o") : net_bud(w, "b");
    int n = atoi(v[4]), h = atoi(v[5]), wd = atoi(v[6]), ch = net->channels[0];
    size_t bytes; float *in = (float *)file_read(v[3], &bytes), *x = NEW(float, bytes / 4);
    for (int i = 0; i < n; i++) for (int k = 0; k < ch; k++) for (int p = 0; p < h * wd; p++) x[((size_t)i * h * wd + p) * ch + k] = in[((size_t)i * ch + k) * h * wd + p];
    Map out[4];
    for (int r = 0; r < 2; r++) { double t = now(); nn_run(net, x, n, h, wd, out); printf("%s %.3fs\n", nn_backend(), now() - t); }
    for (int i = 0; i < net->n_out; i++) { char f[300]; snprintf(f, 300, "%s%d", v[7], i); file_write(f, out[i].v, (size_t)out[i].n * out[i].h * out[i].w * out[i].c * 4); printf("out%d %d %d %d %d\n", i, out[i].n, out[i].h, out[i].w, out[i].c); }
    return 0;
}
