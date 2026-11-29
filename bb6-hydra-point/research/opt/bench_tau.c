// Per-step cost of one recursion depth (binary, children of K limbs) and of the round kernel, single thread.
//   tau(K) = [M(K x 1.585K) + M(1.585K x 1.585K)] / (2*64K steps)   (the two products of a B-node of 2K limbs)
//   round(C) = time of H^(64C)(r), r < 2^(64C), by C passes x <- (x>>64)*3^64 + H^64(x mod 2^64) (LOWLEVEL ll_A), per step
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../lowlevel/ll_kern.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double tmul(size_t an, size_t bn) {
  mp_limb_t *a = malloc(8 * an), *b = malloc(8 * bn), *z = malloc(8 * (an + bn));
  mpn_random(a, an); mpn_random(b, bn);
  double best = 1e9;
  for (int r = 0; r < 5; r++) { int reps = 0; double t0 = now(); do { flint_mpn_mul(z, a, an, b, bn); reps++; } while (now() - t0 < 0.02); double t = (now() - t0) / reps; if (t < best) best = t; }
  free(a); free(b); free(z); return best;
}
int main(void) {
  ll_init(); flint_set_num_threads(1);
  printf("# K_limbs  tau_ns_per_step  t_prod2_us\n");
  for (size_t K = 1; K <= (1u << 16); K *= 2) {
    size_t p = (size_t)(K * 1.585) + 1;
    double t1 = tmul(p, K), t2 = tmul(p, p);
    printf("tau K=%6zu %8.3f ns/step  prod2 %10.3f us\n", K, (t1 + t2) * 1e9 / (128.0 * K), t2 * 1e6);
  }
  for (size_t C = 1; C <= 64; C *= 2) {
    ll_limb *x = malloc(8 * (3 * C + 8)), *o = malloc(8 * (3 * C + 8));
    double best = 1e9;
    for (int r = 0; r < 5; r++) { int reps = 0; double t0 = now(); do { for (size_t i = 0; i < C; i++) x[i] = 0x9E3779B97F4A7C15ULL * (i + reps + 1); ll_A(o, x, C, C); reps++; } while (now() - t0 < 0.02); double t = (now() - t0) / reps; if (t < best) best = t; }
    printf("round C=%3zu %8.3f ns/step\n", C, best * 1e9 / (64.0 * C));
  }
}
