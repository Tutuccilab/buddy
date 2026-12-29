#pragma GCC target("avx512f,avx2,fma")
#include <stdbool.h>
#include <stddef.h>
#define VB 64
#define MR 12
#define NAME(x) x##_avx512
#include "nn_kernel.inc"
