// hp_mul_precomp (cached transform of b) vs flint_mpn_mul: correctness and speed, q x 3^k shapes.
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "hp_mul.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  int lo = atoi(argv[1]), hi = atoi(argv[2]), th = argc > 3 ? atoi(argv[3]) : 1;
  flint_set_num_threads(th);
  for (int lg = lo; lg <= hi; lg++) {
    long K = 1L << lg, bn = K * 1585 / 1000 + 1;
    long ans[3] = {K, bn, bn - 3};
    mp_limb_t *b = malloc(8 * bn), *a = malloc(8 * bn), *z = malloc(16 * bn), *z2 = malloc(16 * bn);
    mpn_random(b, bn); mpn_random(a, bn);
    hp_precomp_t M; double t0 = now();
    if (!hp_precomp_init(&M, b, bn, bn)) { printf("no profile\n"); return 1; }
    double tp = now() - t0;
    printf("K=2^%d bn=%ld np=%lu bits=%lu depth=%lu init=%.1fus:", lg, bn, M.np, M.bits, M.depth, tp * 1e6);
    for (int s = 0; s < 3; s++) {
      long an = ans[s];
      flint_mpn_mul(z, bn >= an ? b : a, bn >= an ? bn : an, bn >= an ? a : b, bn >= an ? an : bn);
      hp_mul_precomp(z2, a, an, &M);
      int ok = mpn_cmp(z, z2, an + bn) == 0;
      int r1 = 0; t0 = now(); do { flint_mpn_mul(z, b, bn, a, an); r1++; } while (now() - t0 < 0.2); double t1 = (now() - t0) / r1;
      int r2 = 0; t0 = now(); do { hp_mul_precomp(z2, a, an, &M); r2++; } while (now() - t0 < 0.2); double t2 = (now() - t0) / r2;
      printf("  an=%ld %s flint=%.1fus pre=%.1fus (x%.2f)", an, ok ? "ok" : "BAD", t1 * 1e6, t2 * 1e6, t1 / t2);
    }
    printf("\n"); fflush(stdout);
    hp_precomp_clear(&M); free(a); free(b); free(z); free(z2);
  }
}
