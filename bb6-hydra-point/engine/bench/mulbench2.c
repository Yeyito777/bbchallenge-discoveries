// Latency of q x 3^k shaped products (1.585K x 1.585K limbs) vs threads, FLINT fft_small.
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  int lo = atoi(argv[1]), hi = atoi(argv[2]); int ths[] = {1, 2, 4, 8, 16};
  flint_set_num_threads(16);
  for (int lg = lo; lg <= hi; lg++) {
    long K = 1L << lg, n = K * 1585 / 1000;
    mp_limb_t *a = malloc(8 * n), *b = malloc(8 * n), *z = malloc(16 * n);
    mpn_random(a, n); mpn_random(b, n);
    printf("K=2^%d (%ld x %ld limbs):", lg, n, n);
    for (int ti = 0; ti < 5; ti++) {
      flint_set_num_workers(15); _flint_set_num_workers(ths[ti] - 1);
      int reps = 0; double t0 = now();
      do { flint_mpn_mul(z, a, n, b, n); reps++; } while (now() - t0 < 0.3);
      double t = (now() - t0) / reps;
      printf("  t%d=%.1fus (%.2f ns/step)", ths[ti], t * 1e6, t * 1e9 / (64.0 * K));
    }
    printf("\n"); fflush(stdout);
    free(a); free(b); free(z);
  }
}
