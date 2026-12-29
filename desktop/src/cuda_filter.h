/* cuda_filter.h - the part of cuda.h that spots.c needs (cuda.c has the code) */
#ifndef CUDA_FILTER_H
#define CUDA_FILTER_H
#include <stdbool.h>
/* a filter of the spot detection on the card (see spots.c). k[axis][0]: the gaussian weights, k[axis][1]: its second
   derivative (kind 2 only), each pointing at the middle of 2 r + 1 values; use[axis] false: that axis is not filtered */
typedef struct { int kind, d, h, w; const unsigned short *in; unsigned short *out; const double *k[3][2]; int r[3][2]; bool use[3]; bool nearest;
                 double *raw;   /* for the check of spots.c: when set, the sums before the last step go here as doubles, and out is not used */ } CudaFilter;
bool cuda_filter(const CudaFilter *f, int rows_most);   /* kind 1 background, 2 LoG; rows_most 0 = as many rows per strip as fit */
bool cuda_maxima(const unsigned short *in, unsigned char *out, int d, int h, int w, const int reach[3], int rows_most);   /* local maxima, see spots.c */
bool cuda_ready(void);                      /* a card is switched on (whatever "use_gpu" says) */
#endif
