// Multiply throughput: GMP mpn_mul vs FLINT flint_mpn_mul (fft_small), balanced n x n limbs.
// usage: mulbench maxlg threads
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  int maxlg = atoi(argv[1]), th = argc > 2 ? atoi(argv[2]) : 1;
  flint_set_num_threads(th);
  gmp_randstate_t rs; gmp_randinit_default(rs);
  for (int lg = 4; lg <= maxlg; lg += 2) {
    long n = 1L << lg;
    mp_limb_t *a = malloc(8 * n), *b = malloc(8 * n), *z = malloc(16 * n), *z2 = malloc(16 * n);
    mpn_random(a, n); mpn_random(b, n);
    double tg = 0, tf = 0; int reps = 0;
    double t0 = now();
    do { double s = now(); mpn_mul(z, a, n, b, n); tg += now() - s; s = now(); flint_mpn_mul(z2, a, n, b, n); tf += now() - s; reps++; } while (now() - t0 < 0.5);
    int ok = mpn_cmp(z, z2, 2 * n) == 0;
    printf("n=2^%d limbs gmp=%.3e s flint=%.3e s  ratio=%.2f  flint ns/limb(out)=%.2f %s\n", lg, tg / reps, tf / reps, tg / tf, tf / reps / (2.0 * n) * 1e9, ok ? "ok" : "MISMATCH");
    fflush(stdout);
    free(a); free(b); free(z); free(z2);
  }
}
