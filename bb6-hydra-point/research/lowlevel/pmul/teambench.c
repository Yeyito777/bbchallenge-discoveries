// hp_mul_precomp_team vs hp_mul_precomp vs flint_mpn_mul on q x 3^(64K) shapes: bit-exactness and latency.
// usage: teambench lo hi maxthreads [an_factor]    (K = 2^lo..2^hi, b = 3^(64K) (bn = 1.585K limbs), a = an_factor*bn limbs)
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sched.h>
#include "hp_team.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  int lo = atoi(argv[1]), hi = atoi(argv[2]), maxth = atoi(argv[3]); double af = argc > 4 ? atof(argv[4]) : 0.8;
  int cpus[LL_TEAM_MAX]; for (int i = 0; i < LL_TEAM_MAX; i++) cpus[i] = i;
  { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(0, &cs); sched_setaffinity(0, sizeof cs, &cs); }
  ll_team_t *T = ll_team_new(maxth, cpus, 0);
  gmp_randstate_t rs; gmp_randinit_default(rs);
  for (int lg = lo; lg <= hi; lg++) {
    long K = 1L << lg;
    mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
    long bn = mpz_size(p), an = (long)(af * bn);
    const mp_limb_t *b = mpz_limbs_read(p);
    mp_limb_t *a = malloc(8 * an), *z0 = malloc(8 * (an + bn)), *z1 = malloc(8 * (an + bn));
    mpn_random(a, an); a[an - 1] |= 1;
    hp_precomp_t M; if (!hp_precomp_init(&M, b, bn, (long)(64 * K * 1.5849625007211562) / 64 + 8 > an ? (long)(64 * K * 1.5849625007211562) / 64 + 8 : an)) { printf("K=2^%d no profile\n", lg); continue; }
    if (an >= bn) flint_mpn_mul(z0, a, an, b, bn); else flint_mpn_mul(z0, b, bn, a, an);
    printf("K=2^%-2d %5ld x %5ld np=%lu bits=%lu |", lg, an, bn, M.np, M.bits);
    int reps; double t0, tf;
    reps = 0; t0 = now(); do { if (an >= bn) flint_mpn_mul(z1, a, an, b, bn); else flint_mpn_mul(z1, b, bn, a, an); reps++; } while (now() - t0 < 0.2); tf = (now() - t0) / reps;
    reps = 0; t0 = now(); do { hp_mul_precomp(z1, a, an, &M); reps++; } while (now() - t0 < 0.2);
    double tp = (now() - t0) / reps;
    int ok = mpn_cmp(z0, z1, an + bn) == 0;
    printf(" flint %7.1f  pre %7.1f %s |", tf * 1e6, tp * 1e6, ok ? "" : "BAD");
    for (int th = 1; th <= maxth; th++) {
      for (long i = 0; i < an + bn; i++) z1[i] = 0;
      hp_mul_precomp_team(z1, a, an, &M, T, th);
      ok = mpn_cmp(z0, z1, an + bn) == 0;
      reps = 0; t0 = now(); do { hp_mul_precomp_team(z1, a, an, &M, T, th); reps++; } while (now() - t0 < 0.2);
      double tt = (now() - t0) / reps;
      printf(" t%d %6.1f%s", th, tt * 1e6, ok ? "" : " BAD");
    }
    printf("   (us; ns/step at t1=%.2f best below)\n", tp * 1e9 / (64.0 * K)); fflush(stdout);
    hp_precomp_clear(&M); free(a); free(z0); free(z1); mpz_clear(p);
  }
}
