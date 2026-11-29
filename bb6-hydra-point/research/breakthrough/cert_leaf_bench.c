/* How much work is the certificate checker per leaf?  One leaf = 1024 steps from a 16-limb input.
 * The checker recomputes H^1024(R) from the logged input R with its own simple code (32-step passes:
 * x = (x >> 32) * 3^32 + H^32(x mod 2^32), H^32 by plain iteration), then folds
 * P = 3^1024 R - 2^1024 H^1024(R) into running sums modulo NP 61-bit primes.
 * Checked here against a bit-by-bit iteration.  Build: gcc -O2 -march=native -o cert_leaf_bench cert_leaf_bench.c
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef unsigned __int128 u128;
#define LIN 16
#define LOUT 27
#define NP 4

static uint64_t pow3_32;                       /* 3^32 < 2^51 */

static void leaf(const uint64_t *R, uint64_t *x) {     /* x = H^1024(R), LOUT limbs */
    int n = LIN;
    memcpy(x, R, LIN * 8); memset(x + LIN, 0, (LOUT - LIN) * 8);
    for (int pass = 0; pass < 32; pass++) {
        uint64_t h = x[0] & 0xffffffffu;
        for (int i = 0; i < 32; i++) h += h >> 1;       /* H^32 of a 32-bit value: < 2^51 */
        u128 carry = h;
        int m = n + 1;                                  /* product grows by < 51 bits per pass */
        for (int i = 0; i < m; i++) {
            uint64_t lo = (x[i] >> 32) | (i + 1 < LOUT ? x[i + 1] << 32 : 0);
            carry += (u128)lo * pow3_32;
            x[i] = (uint64_t)carry; carry >>= 64;
        }
        if (m < LOUT && x[m - 1]) n = m;
        if (n > LOUT - 1) n = LOUT - 1;
    }
}

static void leaf_slow(const uint64_t *R, uint64_t *x) {  /* plain x += x>>1, 1024 times */
    memcpy(x, R, LIN * 8); memset(x + LIN, 0, (LOUT - LIN) * 8);
    for (int s = 0; s < 1024; s++) {
        unsigned c = 0;
        for (int i = 0; i < LOUT; i++) {
            uint64_t sh = (x[i] >> 1) | (i + 1 < LOUT ? x[i + 1] << 63 : 0);
            u128 t = (u128)x[i] + sh + c; x[i] = (uint64_t)t; c = (unsigned)(t >> 64);
        }
    }
}

static inline uint64_t mulmod(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((u128)a * b % p); }
static uint64_t powmod(uint64_t b, uint64_t e, uint64_t p) { uint64_t r = 1; while (e) { if (e & 1) r = mulmod(r, b, p); b = mulmod(b, b, p); e >>= 1; } return r; }
static uint64_t resid(const uint64_t *a, int n, uint64_t p, uint64_t w) {  /* a mod p, w = 2^64 mod p */
    uint64_t r = 0;
    for (int i = n - 1; i >= 0; i--) r = (uint64_t)(((u128)r * w + a[i]) % p);
    return r;
}

int main(int argc, char **argv) {
    long nleaf = argc > 1 ? atol(argv[1]) : 2000000;
    pow3_32 = 1; for (int i = 0; i < 32; i++) pow3_32 *= 3;
    uint64_t primes[NP] = {2305843009213693951ull, 2305843009213693921ull, 2305843009213693907ull, 2305843009213693723ull};
    uint64_t w[NP], t3[NP], t2[NP], s[NP] = {0}, pw[NP];
    for (int k = 0; k < NP; k++) { w[k] = (uint64_t)(((u128)1 << 64) % primes[k]); t3[k] = powmod(3, 1024, primes[k]); t2[k] = powmod(2, 1024, primes[k]); pw[k] = 1; }
    uint64_t R[LIN], x[LOUT], y[LOUT], seed = 88172645463325252ull;
    for (int t = 0; t < 2000; t++) {                    /* correctness against the plain iteration */
        for (int i = 0; i < LIN; i++) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; R[i] = seed; }
        leaf(R, x); leaf_slow(R, y);
        if (memcmp(x, y, sizeof x)) { printf("MISMATCH at test %d\n", t); return 1; }
    }
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    uint64_t sink = 0;
    for (long j = 0; j < nleaf; j++) {
        for (int i = 0; i < LIN; i++) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; R[i] = seed; }
        leaf(R, x);
        for (int k = 0; k < NP; k++) {                  /* s = s*3^1024 + 2^(1024 j) * (3^1024 R - 2^1024 x)  mod p */
            uint64_t p = primes[k], rR = resid(R, LIN, p, w[k]), rx = resid(x, LOUT, p, w[k]);
            uint64_t P = (mulmod(t3[k], rR, p) + p - mulmod(t2[k], rx, p)) % p;
            s[k] = (mulmod(s[k], t3[k], p) + mulmod(pw[k], P, p)) % p;
            pw[k] = mulmod(pw[k], t2[k], p);
        }
        sink ^= x[0];
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / nleaf;
    double N = 114817814715809.0, leaves = N / 1024;
    printf("2000 leaves match the plain iteration\n");
    printf("%ld leaves, %d primes: %.0f ns per leaf (%.3f ns per step)  [sink %llu]\n", nleaf, NP, ns, ns / 1024, (unsigned long long)sink);
    printf("full run: %.3g leaves -> %.0f core-hours on this core\n", leaves, leaves * ns * 1e-9 / 3600);
    return 0;
}
