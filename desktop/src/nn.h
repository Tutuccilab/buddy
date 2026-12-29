/* nn.h - runs the three networks. A network is a list of simple operations on numbered feature maps; the same list
   is run on the processor (nn.c) or on an NVIDIA card (cuda.c). Feature maps are float, batch x height x width x channels. */
#ifndef NN_H
#define NN_H
#include "weights.h"

typedef enum {
    OP_AFFINE,        /* out = in * a + b per channel, then max(0, .) when relu                   (batch norm)     */
    OP_CONV,          /* k x k convolution, stride, padding (zero or mirrored), bias, then relu                    */
    OP_ADD,           /* out = in + in2, then relu                                                                 */
    OP_CONCAT,        /* channels of in, then of in2                                                               */
    OP_MAXPOOL,       /* k x k, stride 2, padding k/2 rounded down (0 for k = 2)                                   */
    OP_UP2,           /* every pixel becomes 2 x 2                                                                 */
    OP_BILINEAR2,     /* enlarged 2x, bilinear, pixel centres aligned                                              */
    OP_MEAN,          /* average over the image: 1 x 1 x channels; relu = scaled to length 1 (Omnipose's "style")  */
    OP_LINEAR,        /* out = W in + b on a 1 x 1 map                                                             */
    OP_ADD_VECTOR,    /* out = in + in2, in2 a 1 x 1 map                                                           */
    /* for stacks (Glint). A stack is one map with its planes below each other: height = planes x rows. Unlike the
       other maps it is stored channel by channel: batch x channels x height x width */
    OP_CONV3,         /* 3 x 3 x 3 convolution, zeros around the stack, bias, then relu                            */
    OP_POOL3,         /* 2 x 2 x 2 maximum                                                                         */
    OP_JOIN3,         /* in doubled in the three directions, then the channels of in2; of both only `cut`          */
    OP_SUM3           /* the channels of a stack, weighted: one channel                                            */
} OpKind;
typedef struct {
    OpKind kind;
    int in, in2, out;
    int ci, co, k, stride;
    bool mirror, relu;
    int planes;              /* CONV3, JOIN3: of the output; POOL3: of the input */
    int cut[4];              /* JOIN3: first row, first column, rows, columns (in pixels of in2) */
    float *w, *b;            /* AFFINE: a, b (ci). CONV: w[k][k][ci][co], b[co]. CONV3: w[3][3][3][ci][co], b[co]. SUM3: w[ci], b[1]. LINEAR: w[co][ci], b[co] */
    void *packed;            /* prepared weights of the processor version */
    u64 gpu[2];              /* w, b on the graphics card */
} Op;
typedef struct Net {
    char *name;
    Op *v; int n, cap;
    int maps;                /* number of feature maps; map 0 is the input */
    int channels[256];
    int outputs[4], n_out;
    void *gpu;               /* cuda.c */
} Net;

Net *net_omnipose(Weights *w, const char *name);          /* in: 2 channels. out: flow y, flow x, distance (, boundary) */
Net *net_bud(Weights *w, const char *name);               /* in: 3 or 4 channels. out: 2 maps at 2x size; 3 classes */
void net_free(Net *net);

typedef struct { float *v; int n, h, w, c; } Map;
/* input: n x h x w x channels. out: one map per output of the network. */
void nn_run(Net *net, const float *input, int n, int h, int w, Map *out);          /* the graphics card when it is on, else the processor */
void nn_run_cpu(Net *net, const float *input, int n, int h, int w, Map *out);
/* the inner loops for this processor (nn_kernel.inc), for networks that are not a list of the operations above (glint.c) */
typedef struct {
    const char *name; int vl;                              /* floats per vector */
    void (*gemm)(int, int, const float *, int, const float *, float *, int, bool);       /* panels of 2 vectors */
    void (*gemm1)(int, int, const float *, int, const float *, float *, int);            /* panels of 1 vector */
    void (*win)(const float *const[6], int, float *, size_t);
    void (*wout)(const float *, size_t, int, const float *, bool, float *, size_t);
} NnKernels;
const NnKernels *nn_kernels(void);
const char *nn_backend(void);                              /* "processor (AVX2)", ... */
#endif
