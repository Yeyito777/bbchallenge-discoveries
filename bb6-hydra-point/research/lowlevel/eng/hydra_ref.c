// Reference = naive/hydra_naive.c verbatim plus env REF_OUT=FILE (little-endian bytes, no trailing zeros). Naive baseline: H(n) = floor(3n/2), computes H^N(x) with the halving identity
//   H^k(2^k q + r) = 3^k q + H^k(r),   H^k = H^(k-k/2) o H^(k/2)
// Plain GMP mpz, single thread, 3^k cached per k. Usage: hydra_naive E [x]  -> N = 2^E, or hydra_naive -n N [x]
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#define BASE 64
typedef struct { uint64_t k; mpz_t v; } p3e;
static p3e cache[256]; static int ncache;
static const mpz_t *pow3(uint64_t k) {
  for (int i = 0; i < ncache; i++) if (cache[i].k == k) return (const mpz_t *)&cache[i].v;
  if (ncache == 256) { fprintf(stderr, "pow3 cache full\n"); exit(1); }
  cache[ncache].k = k; mpz_init(cache[ncache].v); mpz_ui_pow_ui(cache[ncache].v, 3, k);
  return (const mpz_t *)&cache[ncache++].v;
}
static void hk(mpz_t x, uint64_t k) {            // x <- H^k(x), in place
  if (k <= BASE) { for (uint64_t i = 0; i < k; i++) { mpz_mul_ui(x, x, 3); mpz_fdiv_q_2exp(x, x, 1); } return; }
  mpz_t q; mpz_init(q);
  mpz_fdiv_q_2exp(q, x, k); mpz_fdiv_r_2exp(x, x, k);
  uint64_t k1 = k / 2;
  hk(x, k1); hk(x, k - k1);
  if (mpz_sgn(q)) mpz_addmul(x, q, *pow3(k));
  mpz_clear(q);
}
int main(int argc, char **argv) {
  uint64_t N; int ai = 1;
  if (!strcmp(argv[1], "-n")) { N = strtoull(argv[2], 0, 10); ai = 3; } else { N = 1ULL << atoi(argv[1]); ai = 2; }
  mpz_t x; mpz_init_set_ui(x, argc > ai ? strtoul(argv[ai], 0, 10) : 10);
  struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  hk(x, N);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
  printf("N=%llu bits=%zu mod4=%lu time=%.3f\n", (unsigned long long)N, mpz_sizeinbase(x, 2), mpz_fdiv_ui(x, 4), s);
  if (mpz_sizeinbase(x, 10) < 40) gmp_printf("value=%Zd\n", x);
  if (getenv("REF_OUT")) { size_t cnt; unsigned char *b = mpz_export(0, &cnt, -1, 1, 0, 0, x);
    FILE *f = fopen(getenv("REF_OUT"), "wb"); fwrite(b, 1, cnt, f); fclose(f); }
  return 0;
}
