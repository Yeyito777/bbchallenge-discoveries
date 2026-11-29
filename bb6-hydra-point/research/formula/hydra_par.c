// Parity sequence e_0..e_{N-1} of the Hydra orbit H^t(x0), H(n)=floor(3n/2), via the halving recursion
// (same as naive/hydra_naive.c, but the base case records each parity in time order).
// Usage: hydra_par N x0 out.bits [xN.out]   bits packed LSB-first: bit t of the file = e_t.
// If xN.out is given, the full value x_N = H^N(x0) is written there with mpz_out_raw.
#include <stdio.h>
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define BASE 64
typedef struct { uint64_t k; mpz_t v; } p3e;
static p3e cache[256]; static int ncache;
static uint8_t *bits; static uint64_t pos;
static const mpz_t *pow3(uint64_t k) {
  for (int i = 0; i < ncache; i++) if (cache[i].k == k) return (const mpz_t *)&cache[i].v;
  cache[ncache].k = k; mpz_init(cache[ncache].v); mpz_ui_pow_ui(cache[ncache].v, 3, k);
  return (const mpz_t *)&cache[ncache++].v;
}
static void hk(mpz_t x, uint64_t k) {
  if (k <= BASE) {
    for (uint64_t i = 0; i < k; i++) {
      if (mpz_odd_p(x)) bits[pos >> 3] |= 1 << (pos & 7);
      pos++;
      mpz_mul_ui(x, x, 3); mpz_fdiv_q_2exp(x, x, 1);
    }
    return;
  }
  mpz_t q; mpz_init(q);
  mpz_fdiv_q_2exp(q, x, k); mpz_fdiv_r_2exp(x, x, k);
  uint64_t k1 = k / 2;
  hk(x, k1); hk(x, k - k1);
  if (mpz_sgn(q)) mpz_addmul(x, q, *pow3(k));
  mpz_clear(q);
}
int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: hydra_par N x0 out.bits [xN.out]\n"); return 1; }
  uint64_t N = strtoull(argv[1], 0, 10);
  mpz_t x; mpz_init_set_str(x, argv[2], 10);
  bits = calloc((N + 7) / 8, 1);
  hk(x, N);
  if (pos != N) { fprintf(stderr, "pos mismatch\n"); return 1; }
  FILE *f = fopen(argv[3], "wb"); fwrite(bits, 1, (N + 7) / 8, f); fclose(f);
  if (argc > 4) { FILE *g = fopen(argv[4], "wb"); mpz_out_raw(g, x); fclose(g); }
  printf("N=%llu x0=%s bits(xN)=%zu xN mod 4=%lu\n", (unsigned long long)N, argv[2], mpz_sizeinbase(x, 2), mpz_fdiv_ui(x, 4));
  return 0;
}
