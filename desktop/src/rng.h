/* rng.h - the random numbers of NumPy, bit for bit, so that results can be compared with the Python version. */
#ifndef RNG_H
#define RNG_H
#include "base.h"

/* ---- np.random.seed(n) + np.random.shuffle (the old generator: MT19937) ---- */
typedef struct { u32 key[624]; int pos; } Mt;
void mt_seed(Mt *m, u32 seed);                        /* np.random.seed(seed) */
u32 mt_next(Mt *m);                                   /* the next 32 random bits */
u64 mt_interval(Mt *m, u64 max);                      /* a whole number in 0..max, as the old generator draws it */
void mt_shuffle(Mt *m, int *v, int n);                /* np.random.shuffle of a list */

/* ---- np.random.default_rng(n).integers(low, high) (SeedSequence + PCG64) ---- */
typedef struct { u64 state[2], inc[2]; bool has32; u32 saved32; } Pcg;       /* [0] = high half, [1] = low half */
void pcg_seed(Pcg *p, u64 seed);                      /* np.random.default_rng(seed) */
u64 pcg_next64(Pcg *p);
u32 pcg_next32(Pcg *p);
i64 pcg_integers(Pcg *p, i64 low, i64 high);          /* rng.integers(low, high): low <= result < high */
#endif
