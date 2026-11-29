// What would a closed form for c buy?  If c were known by a formula, e_N = 1 xor bit N of floor(c 3^N)
// still needs c to b = 0.585 N bits, 3^N, and one b x 1.585N-bit product.  Times at size N:
//  pow3 = 3^N;  mul = (b-bit c) * 3^N;  sqrt = c via Newton if c were quadratic (mpz_sqrt of a 2b-bit number);
//  pi = c via MPFR's pi algorithm (stands in for "c is a classical constant") ; log2 likewise.
#include <stdio.h>
#include <gmp.h>
#include <mpfr.h>
#include <stdlib.h>
#include <time.h>
static double now() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(int argc, char **argv) {
  unsigned long N = 1UL << atoi(argv[1]); unsigned long b = (unsigned long)(N * 0.5849625) + 64;
  gmp_randstate_t r; gmp_randinit_default(r);
  mpz_t p3, c, y, s; mpz_inits(p3, c, y, s, NULL);
  double t = now(); mpz_ui_pow_ui(p3, 3, N); double tp = now() - t;
  mpz_urandomb(c, r, b); t = now(); mpz_mul(y, c, p3); double tm = now() - t;
  mpz_urandomb(c, r, 2 * b); t = now(); mpz_sqrt(s, c); double ts = now() - t;
  mpfr_t pi; mpfr_init2(pi, b); t = now(); mpfr_const_pi(pi, MPFR_RNDN); double tpi = now() - t;
  mpfr_t l2; mpfr_init2(l2, b); t = now(); mpfr_const_log2(l2, MPFR_RNDN); double tl = now() - t;
  printf("N=2^%s bits(c)=%lu  3^N %.2fs  c*3^N %.2fs  sqrt %.2fs  [route if c quadratic: %.2fs]  pi %.2fs  log2 %.2fs\n",
         argv[1], b, tp, tm, ts, tp + tm + ts, tpi, tl);
  return 0;
}
