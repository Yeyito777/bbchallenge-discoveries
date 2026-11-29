#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include "hp_pbp.h"
#include "hp_rfft.h"
#include "pipe.h"

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

int main(void) {
    printf("=== 1. LEAVES c=12, 16, 20, 24 ===\n");
    int cs[] = {12, 16, 20, 24};
    for (int i = 0; i < 4; i++) {
        double t = 0;
        int bad = pipe_leaf_bench(cs[i], &t);
        printf("  c=%2d: %.3f us/blk = %.4f ns/step (bad=%d)\n", cs[i], t * 1e6, t * 1e9 / (64.0 * cs[i]), bad);
        if (bad) return 1;
    }

    printf("\n=== 2. HP_RFFT EXACTNESS (random, all-ones, edge) ===\n");
    size_t rks[] = {256, 512, 1024, 2048};
    for (int t = 0; t < 4; t++) {
        size_t K = rks[t], an = (size_t)(K * 1.37) + 4, bn = (size_t)(K * 1.585) + 4, zn = an + bn;
        unsigned long *a = calloc(an, 8), *b = calloc(bn, 8), *z1 = calloc(zn, 8), *z2 = calloc(zn, 8);
        uint64_t rng = 0x123456789abcdefULL ^ K;
        for (size_t i = 0; i < bn; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; b[i] = (t == 1) ? ~0UL : rng; }
        hp_rfft_t *M = hp_rfft_init(b, bn, an);
        if (!M) { printf("  K=%zu: hp_rfft_init returned NULL\n", K); return 1; }
        int bad = 0;
        for (int it = 0; it < 20; it++) {
            for (size_t i = 0; i < an; i++) {
                rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
                a[i] = (it == 0) ? ~0UL : (it == 1 ? 0UL : rng);
            }
            if (it == 1) a[0] = 1;
            flint_mpn_mul(z1, b, bn, a, an);
            hp_rfft_mul(z2, a, an, M);
            bad += (memcmp(z1, z2, zn * 8) != 0);
        }
        printf("  K=%4zu (an=%4zu, bn=%4zu): 20 cases bad=%d\n", K, an, bn, bad);
        hp_rfft_clear(M); free(a); free(b); free(z1); free(z2);
        if (bad) return 1;
    }

    printf("\n=== 3. HP_PBP_MUL EXACTNESS & SPEED (1t and 4t) ===\n");
    flint_set_num_threads(4);
    size_t pks[] = {4096, 32768, 131072, 524288};
    printf("%8s %7s | %8s %8s %6s | %8s %8s %6s | %6s\n",
           "K", "out_MB", "FL1t_ms", "PBP1t_ms", "r1t", "FL4t_ms", "PBP4t_ms", "r4t", "scr/o");
    for (int t = 0; t < 4; t++) {
        size_t K = pks[t], an = (size_t)(K * 0.585) + 4, bn = (size_t)(K * 1.585) + 4, zn = an + bn;
        unsigned long *a = calloc(an, 8), *b = calloc(bn, 8), *z1 = calloc(zn, 8), *z2 = calloc(zn, 8);
        uint64_t rng = 0xfeedface12345678ULL ^ K;
        for (size_t i = 0; i < an; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; a[i] = rng; }
        for (size_t i = 0; i < bn; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; b[i] = rng; }

        int ok = 1;
        /* Also test all-ones adversarial case at K=4096 and 32768 */
        if (t <= 1) {
            memset(a, 0xff, an * 8); memset(b, 0xff, bn * 8);
            _flint_set_num_workers(3);
            flint_mpn_mul(z1, b, bn, a, an);
            hp_pbp_mul(z2, a, an, b, bn, 4);
            if (memcmp(z1, z2, zn * 8) != 0) { printf("  ALL-ONES FAIL at K=%zu!\n", K); ok = 0; }
            for (size_t i = 0; i < an; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; a[i] = rng; }
            for (size_t i = 0; i < bn; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; b[i] = rng; }
        }

        _flint_set_num_workers(0);
        double t0 = now_s(); flint_mpn_mul(z1, b, bn, a, an); double tf1 = (now_s() - t0) * 1e3;
        size_t scr = 0;
        t0 = now_s(); hp_pbp_mul_ex(z2, a, an, b, bn, 1, &scr); double tp1 = (now_s() - t0) * 1e3;
        ok &= (memcmp(z1, z2, zn * 8) == 0);

        _flint_set_num_workers(3);
        t0 = now_s(); flint_mpn_mul(z1, b, bn, a, an); double tf4 = (now_s() - t0) * 1e3;
        t0 = now_s(); hp_pbp_mul_ex(z2, a, an, b, bn, 4, &scr); double tp4 = (now_s() - t0) * 1e3;
        ok &= (memcmp(z1, z2, zn * 8) == 0);

        printf("%8zu %7.2f | %8.2f %8.2f %5.2fx | %8.2f %8.2f %5.2fx | %5.2fx %s\n",
               K, zn*8.0/1e6, tf1, tp1, tp1/tf1, tf4, tp4, tp4/tf4, scr/(zn*8.0), ok ? "EXACT" : "FAIL");
        free(a); free(b); free(z1); free(z2);
        if (!ok) return 1;
    }
    return 0;
}
