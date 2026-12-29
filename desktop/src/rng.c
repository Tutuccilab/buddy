/* rng.c - the random numbers of NumPy (MT19937 with the old shuffle, SeedSequence + PCG64 with bounded whole numbers). */
#include "rng.h"

/* ---- MT19937 ------------------------------------------------------------------------------------ */
void mt_seed(Mt *m, u32 seed)
{
    for (int i = 0; i < 624; i++) {
        m->key[i] = seed;
        seed = 1812433253u * (seed ^ (seed >> 30)) + (u32)i + 1;
    }
    m->pos = 624;
}

u32 mt_next(Mt *m)
{
    if (m->pos == 624) {
        u32 *k = m->key;
        for (int i = 0; i < 624; i++) {
            u32 y = (k[i] & 0x80000000u) | (k[(i + 1) % 624] & 0x7fffffffu);
            k[i] = k[(i + 397) % 624] ^ (y >> 1) ^ ((y & 1) ? 0x9908b0dfu : 0);
        }
        m->pos = 0;
    }
    u32 y = m->key[m->pos++];
    y ^= y >> 11;
    y ^= (y << 7) & 0x9d2c5680u;
    y ^= (y << 15) & 0xefc60000u;
    y ^= y >> 18;
    return y;
}

/* random bits under the smallest mask that covers max, drawn again until the number fits */
u64 mt_interval(Mt *m, u64 max)
{
    if (max == 0) return 0;
    u64 mask = max, value;
    mask |= mask >> 1; mask |= mask >> 2; mask |= mask >> 4;
    mask |= mask >> 8; mask |= mask >> 16; mask |= mask >> 32;
    if (max <= 0xffffffffu) {
        while ((value = (mt_next(m) & mask)) > max) {}
    } else {
        for (;;) {
            u64 hi = mt_next(m), lo = mt_next(m);                 /* 64 bits = two draws, the first is the high half */
            value = ((hi << 32) | lo) & mask;
            if (value <= max) break;
        }
    }
    return value;
}

void mt_shuffle(Mt *m, int *v, int n)
{
    for (int i = n - 1; i >= 1; i--) {
        int j = (int)mt_interval(m, (u64)i);
        int t = v[i]; v[i] = v[j]; v[j] = t;
    }
}

/* ---- SeedSequence -------------------------------------------------------------------------------- */
static u32 hash_mix(u32 value, u32 *hash)
{
    value ^= *hash;
    *hash *= 0x931e8875u;
    value *= *hash;
    value ^= value >> 16;
    return value;
}

static u32 mix(u32 x, u32 y)
{
    u32 r = 0xca01f9ddu * x - 0x4973f715u * y;
    r ^= r >> 16;
    return r;
}

/* the first `count` 32-bit words that np.random.SeedSequence(seed) gives */
static void seed_words(u64 seed, u32 *out, int count)
{
    u32 entropy[2] = { (u32)seed, (u32)(seed >> 32) }, pool[4], hash = 0x43b0d7e5u;
    int words = entropy[1] ? 2 : 1;
    for (int i = 0; i < 4; i++) pool[i] = hash_mix(i < words ? entropy[i] : 0, &hash);
    for (int s = 0; s < 4; s++) for (int d = 0; d < 4; d++)
        if (s != d) pool[d] = mix(pool[d], hash_mix(pool[s], &hash));
    hash = 0x8b51f9ddu;
    for (int i = 0; i < count; i++) {
        u32 v = pool[i % 4];
        v ^= hash;
        hash *= 0x58f38dedu;
        v *= hash;
        v ^= v >> 16;
        out[i] = v;
    }
}

/* ---- PCG64 (128-bit state as two halves: [0] high, [1] low) ---------------------------------------- */
static void mul128(const u64 a[2], const u64 b[2], u64 out[2])
{
    u64 a0 = a[1] & 0xffffffffu, a1 = a[1] >> 32, b0 = b[1] & 0xffffffffu, b1 = b[1] >> 32;
    u64 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    u64 mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);
    u64 hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    out[1] = (mid << 32) | (p00 & 0xffffffffu);
    out[0] = hi + a[0] * b[1] + a[1] * b[0];
}

static void pcg_step(Pcg *p)
{
    static const u64 mult[2] = { 0x2360ed051fc65da4ull, 0x4385df649fccf645ull };
    u64 t[2];
    mul128(p->state, mult, t);
    u64 lo = t[1] + p->inc[1];
    p->state[0] = t[0] + p->inc[0] + (lo < t[1]);
    p->state[1] = lo;
}

void pcg_seed(Pcg *p, u64 seed)
{
    u32 w[8];
    seed_words(seed, w, 8);
    u64 s[4];
    for (int i = 0; i < 4; i++) s[i] = (u64)w[2 * i] | ((u64)w[2 * i + 1] << 32);
    /* state = s[0]:s[1], stream = s[2]:s[3] */
    p->inc[0] = (s[2] << 1) | (s[3] >> 63);
    p->inc[1] = (s[3] << 1) | 1;
    p->state[0] = p->state[1] = 0;
    pcg_step(p);
    u64 lo = p->state[1] + s[1];
    p->state[0] += s[0] + (lo < s[1]);
    p->state[1] = lo;
    pcg_step(p);
    p->has32 = false;
    p->saved32 = 0;
}

u64 pcg_next64(Pcg *p)
{
    pcg_step(p);
    u64 x = p->state[0] ^ p->state[1];
    int rot = (int)(p->state[0] >> 58);
    return (x >> rot) | (x << ((64 - rot) & 63));
}

/* 32 bits: the low half of a 64-bit draw first, its high half at the next call */
u32 pcg_next32(Pcg *p)
{
    if (p->has32) { p->has32 = false; return p->saved32; }
    u64 v = pcg_next64(p);
    p->has32 = true;
    p->saved32 = (u32)(v >> 32);
    return (u32)v;
}

/* Lemire's method without bias, as NumPy's Generator.integers uses it */
i64 pcg_integers(Pcg *p, i64 low, i64 high)
{
    if (high <= low) fail("random number: empty range %lld..%lld", (long long)low, (long long)high);
    u64 range = (u64)high - (u64)low - 1;                     /* largest offset */
    if (range == 0) return low;
    if (range <= 0xffffffffu) {
        if (range == 0xffffffffu) return (i64)((u64)low + pcg_next32(p));
        u32 n = (u32)range + 1;
        u64 m = (u64)pcg_next32(p) * n;
        u32 left = (u32)m;
        if (left < n) {
            u32 limit = (0xffffffffu - (u32)range) % n;
            while (left < limit) { m = (u64)pcg_next32(p) * n; left = (u32)m; }
        }
        return (i64)((u64)low + (m >> 32));
    }
    if (range == 0xffffffffffffffffull) return (i64)((u64)low + pcg_next64(p));
    /* 64-bit range: the same method with a 128-bit product */
    u64 n = range + 1, x[2] = { 0, pcg_next64(p) }, k[2] = { 0, n }, m[2];
    mul128(x, k, m);
    if (m[1] < n) {
        u64 limit = (0xffffffffffffffffull - range) % n;
        while (m[1] < limit) { x[1] = pcg_next64(p); mul128(x, k, m); }
    }
    return (i64)((u64)low + m[0]);
}
