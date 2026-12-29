/* weights.h - network weights straight from PyTorch's .pt files (a zip with a pickle in it; nothing in it is executed). */
#ifndef WEIGHTS_H
#define WEIGHTS_H
#include "base.h"
typedef struct { char *name; int ndim, shape[4]; float *v; size_t n; } Tensor;
typedef struct { char *path; Tensor *v; int n, cap; } Weights;
Weights *weights_load(const char *path);
Tensor *weights_get(Weights *w, const char *name);     /* fails when absent */
bool weights_has(Weights *w, const char *name);
void weights_free(Weights *w);
#endif
