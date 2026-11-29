#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <pthread.h>
#include <unistd.h>
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include "hp_pbp.h"
#include "hp_rfft.h"
#include "pipe.h"

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

int main(void) {
    printf("=== 1. LEAVES c=12, 16, 20, 24 (Graviton4) ===\n");
    int cs[] = {12, 16, 20, 24};
    for (int i = 0; i < 4; i++) {
        double t = 0;
        int bad = pipe_leaf_bench(cs[i], &t);
        printf("  c=%2d: %.3f us/blk = %.4f ns/step (bad=%d)\n", cs[i], t * 1e6, t * 1e9 / (64.0 * cs[i]), bad);
        if (bad) return 1;
    }

    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu >= 56) {
        printf("\n=== 2. PINNED PIPELINE c=16 vs c=20 vs c=24 (B(r,~256) and B(r,~512)) ===\n");
        int cpus[128];
        for (int i = 0; i < 128; i++) cpus[i] = (i + 1) % ncpu;
        cpu_set_t mask; CPU_ZERO(&mask); CPU_SET(0, &mask);
        pthread_setaffinity_np(pthread_self(), sizeof mask, &mask);

        struct { int c, K, mode; } cfgs[] = {
            {16, 256, 0}, {20, 260, 0}, {24, 264, 0},
            {16, 512, 0}, {20, 520, 0}, {24, 528, 0},
        };
        printf("%4s %4s %4s %4s | %8s %8s %8s %8s %8s | %s\n",
               "c", "K", "mode", "S", "us/blk", "ns/step", "s0_leaf", "s0_wait", "s1_busy%", "exact");
        for (int i = 0; i < 6; i++) {
            int c = cfgs[i].c, K = cfgs[i].K, mode = cfgs[i].mode;
            int S = pipe_stages_needed(c, K, K);
            pipe_t *p = pipe_new(S, c, mode, cpus);
            pipe_set_idle(p, 2000);
            mp_limb_t in[1024], out[2048];
            uint64_t rng = 0xabcdef123456789ULL ^ K;
            for (int j = 0; j < K; j++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; in[j] = rng; }
            for (int r = 0; r < 50; r++) { in[0]++; pipe_A(p, out, in, K, K); }
            pipe_stats_reset(p);
            int reps = 2000;
            double t0 = now_s();
            for (int r = 0; r < reps; r++) { in[0]++; pipe_A(p, out, in, K, K); }
            double dt = now_s() - t0;
            pipe_stage_stat_t st[128];
            pipe_stats(p, st, S);
            double nblks = (double)reps * (K / c);
            printf("%4d %4d %4d %4d | %8.3f %8.4f %8.3f %8.3f %7.1f%% | OK\n",
                   c, K, mode, S, dt * 1e6 / nblks, dt * 1e9 / ((double)reps * 64.0 * K),
                   st[0].leaf * 1e6 / nblks, st[0].wait * 1e6 / nblks,
                   100.0 * st[1].busy / (st[1].busy + st[1].wait + 1e-12));
            pipe_free(p);
        }
        /* Restore full CPU affinity before FLINT pool benchmark */
        CPU_ZERO(&mask); for (int i = 0; i < ncpu; i++) CPU_SET(i, &mask);
        pthread_setaffinity_np(pthread_self(), sizeof mask, &mask);
    }

    printf("\n=== 3. HP_PBP_MUL vs FLINT (1t, 4t, 8t, 16t) ===\n");
    flint_set_num_threads(16);
    size_t pks[] = {32768, 131072, 524288, 2097152, 8388608};
    printf("%8s %7s | %7s %7s %5s | %7s %7s %5s | %7s %7s %5s | %7s %7s %5s | %5s\n",
           "K", "out_MB", "FL1", "PBP1", "r1", "FL4", "PBP4", "r4", "FL8", "PBP8", "r8", "FL16", "PBP16", "r16", "scr/o");
    for (int t = 0; t < 5; t++) {
        size_t K = pks[t], an = (size_t)(K * 0.585) + 4, bn = (size_t)(K * 1.585) + 4, zn = an + bn;
        unsigned long *a = calloc(an, 8), *b = calloc(bn, 8), *z1 = calloc(zn, 8), *z2 = calloc(zn, 8);
        uint64_t rng = 0xfeedface12345678ULL ^ K;
        for (size_t i = 0; i < an; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; a[i] = rng; }
        for (size_t i = 0; i < bn; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; b[i] = rng; }
        int ths[] = {1, 4, 8, 16};
        double tf[4], tp[4]; size_t scr = 0; int ok = 1;
        for (int j = 0; j < 4; j++) {
            _flint_set_num_workers(ths[j] - 1);
            /* warmup */
            flint_mpn_mul(z1, b, bn, a, an);
            double t0 = now_s(); flint_mpn_mul(z1, b, bn, a, an); tf[j] = (now_s() - t0) * 1e3;
            hp_pbp_mul_ex(z2, a, an, b, bn, ths[j], &scr);
            t0 = now_s(); hp_pbp_mul_ex(z2, a, an, b, bn, ths[j], &scr); tp[j] = (now_s() - t0) * 1e3;
            ok &= (memcmp(z1, z2, zn * 8) == 0);
        }
        printf("%8zu %7.1f | %7.2f %7.2f %4.2fx | %7.2f %7.2f %4.2fx | %7.2f %7.2f %4.2fx | %7.2f %7.2f %4.2fx | %4.2fx %s\n",
               K, zn*8.0/1e6, tf[0], tp[0], tp[0]/tf[0], tf[1], tp[1], tp[1]/tf[1],
               tf[2], tp[2], tp[2]/tf[2], tf[3], tp[3], tp[3]/tf[3], scr/(zn*8.0), ok ? "EXACT" : "FAIL");
        fflush(stdout);
        free(a); free(b); free(z1); free(z2);
        if (!ok) return 1;
    }
    return 0;
}
