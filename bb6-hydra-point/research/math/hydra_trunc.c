// Truncated halving recursion: computes H^k(x) mod 2^w using only x mod 2^(k+w).
//   H^k(2^k q + r) = 3^k q + H^k(r),  H^k(x) mod 2^w depends only on x mod 2^(k+w).
// hydra_trunc [-n N | E] [w] [split]  -> H^N(10) mod 2^w (w=0: full value), top split fraction (default 0.5)
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#define BASE 64
#define FULL UINT64_MAX
typedef struct { uint64_t k; mpz_t v; } p3e;
static p3e cache[512]; static int ncache;
static const mpz_t *pow3(uint64_t k) {
  for (int i = 0; i < ncache; i++) if (cache[i].k == k) return (const mpz_t *)&cache[i].v;
  if (ncache == 512) { fprintf(stderr, "pow3 cache full\n"); exit(1); }
  cache[ncache].k = k; mpz_init(cache[ncache].v); mpz_ui_pow_ui(cache[ncache].v, 3, k);
  return (const mpz_t *)&cache[ncache++].v;
}
static uint64_t sat(uint64_t a, uint64_t b) { return (a == FULL || b == FULL) ? FULL : a + b; }
static double topsplit = 0.5; static int depth;
static void hkm(mpz_t x, uint64_t k, uint64_t w) {   // x <- H^k(x) mod 2^w
  if (w != FULL) mpz_fdiv_r_2exp(x, x, k + w);
  if (k <= BASE) {
    for (uint64_t i = 0; i < k; i++) { mpz_mul_ui(x, x, 3); mpz_fdiv_q_2exp(x, x, 1); }
    if (w != FULL) mpz_fdiv_r_2exp(x, x, w);
    return;
  }
  mpz_t q; mpz_init(q);
  mpz_fdiv_q_2exp(q, x, k); mpz_fdiv_r_2exp(x, x, k);
  uint64_t k1 = depth == 0 ? (uint64_t)(k * topsplit) : k / 2, k2 = k - k1;
  depth++;
  hkm(x, k1, sat(k2, w)); hkm(x, k2, w);
  depth--;
  if (mpz_sgn(q)) {
    if (w != FULL && mpz_sizeinbase(q, 2) + 1.585 * k > w) {
      mpz_t t; mpz_init(t);
      mpz_fdiv_r_2exp(q, q, w); mpz_fdiv_r_2exp(t, *pow3(k), w);
      mpz_addmul(x, q, t); mpz_fdiv_r_2exp(x, x, w); mpz_clear(t);
    } else { mpz_addmul(x, q, *pow3(k)); if (w != FULL) mpz_fdiv_r_2exp(x, x, w); }
  }
  mpz_clear(q);
}
int main(int argc, char **argv) {
  uint64_t N; int ai = 1;
  if (!strcmp(argv[1], "-n")) { N = strtoull(argv[2], 0, 10); ai = 3; } else { N = 1ULL << atoi(argv[1]); ai = 2; }
  uint64_t w = argc > ai ? strtoull(argv[ai], 0, 10) : 2; if (w == 0) w = FULL;
  if (argc > ai + 1) topsplit = atof(argv[ai + 1]);
  mpz_t x; mpz_init_set_ui(x, 10);
  struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  hkm(x, N, w);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
  printf("N=%llu w=%lld split=%.3f mod4=%lu time=%.3f\n", (unsigned long long)N, w == FULL ? -1LL : (long long)w, topsplit, mpz_fdiv_ui(x, 4), s);
  { mpz_t lo; mpz_init(lo); mpz_fdiv_r_2exp(lo, x, 64); gmp_printf("low64=%Zx\n", lo); }
  return 0;
}
