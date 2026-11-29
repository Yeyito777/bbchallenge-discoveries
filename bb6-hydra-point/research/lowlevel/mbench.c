// cycles per limb of ll2_mul1c (in place, repeated on the same buffer) vs GMP mpn_mul_1
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "ll_kern2.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  double ghz = argc > 1 ? atof(argv[1]) : 3.3;
  for (int n = 8; n <= 256; n *= 2) {
    ll2_limb x[300]; for (int i = 0; i < n; i++) x[i] = 0x9e3779b97f4a7c15ULL * (i + 1);
    long reps = 0; double t0 = now(), t; ll2_limb c = 0;
    do { for (int r = 0; r < 1000; r++) c += ll2_mul1c(x, n, 12157665459056928801ULL, c); reps += 1000; t = now() - t0; } while (t < 0.1);
    double a = t / reps / n * 1e9 * ghz;
    reps = 0; t0 = now();
    do { for (int r = 0; r < 1000; r++) c += mpn_mul_1(x, x, n, 12157665459056928801ULL); reps += 1000; t = now() - t0; } while (t < 0.1);
    printf("n=%3d  ll2_mul1c %.2f c/limb   mpn_mul_1 %.2f c/limb  (%lu)\n", n, a, t / reps / n * 1e9 * ghz, (unsigned long)(c & 1));
  }
}
