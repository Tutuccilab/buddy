/* The inner loops of the convolutions, compiled three times (SSE2, AVX2, AVX-512). VB = bytes per vector, MR = rows per
   call, NAME(x) = x with the suffix of the version. */
typedef float V __attribute__((vector_size(VB), aligned(4), may_alias));
#define VL (VB / 4)
#define NR (2 * VL)
#define LD(p) (*(const V *)(p))
#define ST(p, v) (*(V *)(p) = (v))

/* C[m][NR] = sum over k of A[m][k] * B[k][NR], added to C when `add` */
static inline __attribute__((always_inline)) void NAME(rows)(int m, int K, const float *A, int lda, const float *B, float *C, int ldc, bool add) {
    V c[MR][2];
    for (int i = 0; i < m; i++) for (int j = 0; j < 2; j++) c[i][j] = add ? LD(C + i * ldc + j * VL) : (V){0};
    for (int k = 0; k < K; k++, B += NR) {
        V b0 = LD(B), b1 = LD(B + VL);
#pragma GCC unroll 16
        for (int i = 0; i < m; i++) { V a = A[i * lda + k] - (V){0}; c[i][0] += a * b0; c[i][1] += a * b1; }
    }
    for (int i = 0; i < m; i++) for (int j = 0; j < 2; j++) ST(C + i * ldc + j * VL, c[i][j]);
}
void NAME(gemm)(int M, int K, const float *A, int lda, const float *B, float *C, int ldc, bool add) {
    int i = 0;
    for (; i + MR <= M; i += MR) NAME(rows)(MR, K, A + i * lda, lda, B, C + i * ldc, ldc, add);
    for (; i + 2 <= M; i += 2) NAME(rows)(2, K, A + i * lda, lda, B, C + i * ldc, ldc, add);
    for (; i < M; i++) NAME(rows)(1, K, A + i * lda, lda, B, C + i * ldc, ldc, add);
}
/* the same with one vector per panel (B[k][VL]): less is wasted on networks with few channels (glint.c) */
static inline __attribute__((always_inline)) void NAME(rows1)(int m, int K, const float *A, int lda, const float *B, float *C, int ldc) {
    V c[12];
    for (int i = 0; i < m; i++) c[i] = (V){0};
    for (int k = 0; k < K; k++, B += VL) {
        V b = LD(B);
#pragma GCC unroll 16
        for (int i = 0; i < m; i++) c[i] += (A[i * lda + k] - (V){0}) * b;
    }
    for (int i = 0; i < m; i++) ST(C + i * ldc, c[i]);
}
void NAME(gemm1)(int M, int K, const float *A, int lda, const float *B, float *C, int ldc) {
    int i = 0;
    for (; i + 12 <= M; i += 12) NAME(rows1)(12, K, A + i * lda, lda, B, C + i * ldc, ldc);
    for (; i + 4 <= M; i += 4) NAME(rows1)(4, K, A + i * lda, lda, B, C + i * ldc, ldc);
    for (; i < M; i++) NAME(rows1)(1, K, A + i * lda, lda, B, C + i * ldc, ldc);
}
/* Winograd F(4x4, 3x3): in[6][6] pixels (row pointers, pixel stride = C) -> 36 values per channel */
static inline void NAME(bt)(const V x[6], V y[6]) {
    V a = x[4] - 4 * x[2], b = x[3] - 4 * x[1], c = x[4] - x[2], d = 2 * (x[3] - x[1]);
    y[0] = 4 * x[0] - 5 * x[2] + x[4]; y[1] = a + b; y[2] = a - b; y[3] = c + d; y[4] = c - d; y[5] = 4 * x[1] - 5 * x[3] + x[5];
}
void NAME(wino_in)(const float *const row[6], int C, float *out, size_t plane) {       /* C a multiple of VL */
    for (int c = 0; c < C; c += VL) {
        V t[6][6], x[6], y[6];
        for (int i = 0; i < 6; i++) { for (int j = 0; j < 6; j++) x[j] = LD(row[i] + j * C + c); NAME(bt)(x, t[i]); }
        for (int j = 0; j < 6; j++) { for (int i = 0; i < 6; i++) x[i] = t[i][j]; NAME(bt)(x, y); for (int i = 0; i < 6; i++) ST(out + (size_t)(i * 6 + j) * plane + c, y[i]); }
    }
}
static inline void NAME(at)(const V x[6], V y[4]) {
    V a = x[1] + x[2], b = x[3] + x[4], c = x[1] - x[2], d = x[3] - x[4];
    y[0] = x[0] + a + b; y[1] = c + 2 * d; y[2] = a + 4 * b; y[3] = c + 8 * d + x[5];
}
void NAME(wino_out)(const float *in, size_t plane, int C, const float *bias, bool relu, float *out, size_t row) {   /* 4 x 4 pixels, C a multiple of VL */
    for (int c = 0; c < C; c += VL) {
        V t[6][4], x[6], y[4], b = LD(bias + c), zero = {0};
        for (int i = 0; i < 6; i++) { for (int j = 0; j < 6; j++) x[j] = LD(in + (size_t)(i * 6 + j) * plane + c); NAME(at)(x, t[i]); }
        for (int j = 0; j < 4; j++) {
            for (int i = 0; i < 6; i++) x[i] = t[i][j];
            NAME(at)(x, y);
            for (int i = 0; i < 4; i++) { V v = y[i] + b; if (relu) v = (V)((v > zero) & (__typeof__(v > zero))v); ST(out + (size_t)i * row + j * C + c, v); }
        }
    }
}
#undef VL
#undef NR
#undef LD
#undef ST
