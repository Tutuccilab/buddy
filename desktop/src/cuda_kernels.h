/* cuda_kernels.h - what cuda.c, the programs for the graphics card (cuda_kernels.c) and the emulator of the tests share.

   Every kernel has the same parameters, so that there is one way to pass them:

       (x, y, out, wt, b,  h, w, H, W, ci, co, k, stride, flags, image, first)

   x, y: the inputs, out: the output, wt, b: weights and bias (0 when unused). h, w: size of the input, H, W: size of
   the output, ci, co: channels of input and output. The 5 pointers are 64 bit, the 11 numbers 32 bit.

   Threads: blocks of CUDA_BLOCK x 1 x 1 threads. Row y of the grid is one image of the batch (image + row); along x
   the threads count up from `first`. What one thread computes depends on the kernel (see cuda_kernels.c). */
#ifndef CUDA_KERNELS_H
#define CUDA_KERNELS_H

#define CUDA_BLOCK 256           /* threads per block */
#define CUDA_COPAD 16            /* the weights of a convolution are laid out for a multiple of this many output channels */
#define CUDA_COPAD3 12           /* the same for the 3 x 3 x 3 convolution, which is also the number of channels per thread */
#define CUDA_TILES 32            /* its tiles are filled up to a multiple of this: threads next to each other read values next to each other */
#define CUDA_RELU 1              /* flags */
#define CUDA_MIRROR 2
#define CUDA_POINTERS 5
#define CUDA_NUMBERS 11

#define CUDA_KERNELS(K) \
    K(k_affine) K(k_conv) K(k_conv_g) K(k_conv16) K(k_conv16_g) K(k_add) K(k_add_vector) K(k_concat) K(k_maxpool) K(k_up2) K(k_bilinear2) K(k_mean) K(k_unit) K(k_linear) \
    K(k_wino_in) K(k_wino_mul) K(k_wino_out) K(k_pool3) K(k_join3) K(k_sum3) \
    K(k_s_double) K(k_s_pass) K(k_s_add) K(k_s_background) K(k_s_log) K(k_s_max) K(k_s_peak)
#define CUDA_ENUM(name) CUDA_##name,
enum { CUDA_KERNELS(CUDA_ENUM) CUDA_KERNEL_COUNT };

#define CUDA_PARAMS const float *x, const float *y, float *out, const float *wt, const float *b, \
                    int h, int w, int H, int W, int ci, int co, int k, int stride, int flags, int image, int first

extern const char cuda_ptx[];    /* cuda_ptx.c: cuda_kernels.c compiled for the card, as text, 0-terminated */
#endif
