/* cuda.h - the networks on an NVIDIA card. Uses only the graphics driver (nvcuda.dll / libcuda.so.1), loaded when it is there. */
#ifndef CUDA_H
#define CUDA_H
#include "nn.h"
bool cuda_start(void);                      /* true when a usable card was found and switched on */
void cuda_enable(bool on);                  /* "use_gpu" of the config */
bool cuda_on(void);
const char *cuda_name(void);                /* e.g. "NVIDIA GeForce RTX 3060" */
const char *cuda_problem(void);             /* why there is no card, for the log */
bool cuda_run(Net *net, const float *input, int n, int h, int w, Map *out);    /* false: use the processor instead */
bool cuda_run_to(Net *net, const float *input, int n, int h, int w, Map *out, float *space);      /* the first result goes to space, which is large enough (NULL: new memory) */
void cuda_net_free(Net *net);
void cuda_keep(bool on);                    /* keep the card's memory between runs; false gives it back */
extern double *cuda_clock;                  /* when set, seconds are added: [0] copying to the card, [1] back, [2 + i] operation i */
#include "cuda_filter.h"
int cuda_conv_variants(void);                /* the convolution kernels, for buddy --gpu-timing */
const char *cuda_conv_name(int variant);
double cuda_measure(int variant, int launch_log2, double *seconds_per_op);
#endif
