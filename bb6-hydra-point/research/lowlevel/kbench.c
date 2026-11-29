// ll_A correctness (vs mpz direct iteration of H) and speed (ns per Hydra step) at small K.
// usage: kbench [Kmax] [nfactor]   input length n = ceil(nfactor*K)+1 random limbs (default 1.6)
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "ll_kern.h"
#if defined(__x86_64__)
#include "ll_kern40.h"
#endif
#include "ll_kern2.h"
#ifndef KFN
#define KFN ll_A
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint64_t rs = 88172645463325252ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static int check(const ll_limb *in, size_t n, uint64_t K) {
  ll_limb out[512]; size_t on = KFN(out, in, n, K);
  mpz_t x; mpz_init(x); mpz_import(x, n, -1, 8, 0, 0, in);
  for (uint64_t i = 0; i < 64 * K; i++) { mpz_mul_ui(x, x, 3); mpz_fdiv_q_2exp(x, x, 1); }
  int ok = mpz_size(x) == on && (on == 0 || mpn_cmp(mpz_limbs_read(x), out, on) == 0);
  mpz_clear(x); return ok;
}
int main(int argc, char **argv) {
  int kmax = argc > 1 ? atoi(argv[1]) : 64; double nf = argc > 2 ? atof(argv[2]) : 1.6;
  ll_init(); ll2_init();
#if defined(__x86_64__)
  ll40_init();
#endif
  // correctness: edge values and random, many K and n
  int bad = 0, tot = 0;
  ll_limb in[512];
  for (uint64_t K = 1; K <= 9; K++) for (size_t n = 0; n <= 12; n++) for (int t = 0; t < 40; t++) {
    for (size_t i = 0; i < n; i++) { uint64_t v = rnd(); int m = t % 5; in[i] = m == 0 ? v : m == 1 ? ~0ULL : m == 2 ? 0 : m == 3 ? (v & 1) : (v >> (v & 63)); }
    if (n && !in[n - 1]) in[n - 1] = 1;
    bad += !check(in, n, K); tot++;
  }
  for (int t = 0; t < 30; t++) { uint64_t K = 1 + rnd() % 40; size_t n = 1 + rnd() % 70; for (size_t i = 0; i < n; i++) in[i] = rnd(); in[n-1] |= 1; bad += !check(in, n, K); tot++; }
  printf("check: %d/%d bad\n", bad, tot);
  if (bad) return 1;
  int k0 = getenv("KONLY") ? atoi(getenv("KONLY")) : 1;
  for (int K = k0; K <= kmax; K *= 2) {
    size_t n = (size_t)(nf * K) + 1;
    ll_limb buf[2][512]; for (size_t i = 0; i < n; i++) buf[0][i] = rnd(); buf[0][n-1] |= 1ULL << 63;
    long reps = 0; double t0 = now(), t; size_t on = 0;
    do { for (int r = 0; r < 64; r++) { on = KFN(buf[1], buf[0], n, K); buf[0][0] ^= buf[1][0]; } reps += 64; t = now() - t0; } while (t < 0.2);
    printf("K=%3d n=%3zu out=%3zu  %8.1f ns/call  %.3f ns/step\n", K, n, on, t / reps * 1e9, t / reps * 1e9 / (64.0 * K));
  }
}
