#pragma GCC target("avx2,fma")
#include <stdbool.h>
#include <stddef.h>
#define VB 32
#define MR 6
#define NAME(x) x##_avx2
#include "nn_kernel.inc"
