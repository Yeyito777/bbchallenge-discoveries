// Statistical / structural tests on a packed parity file (bit t = e_t, LSB-first).
// Usage: seqtests FILE NBITS
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
static uint64_t *w; static uint64_t N;
static inline int bit(uint64_t t) { return (w[t >> 6] >> (t & 63)) & 1; }
static inline uint64_t word_at(uint64_t t) {          // bits t..t+63
  uint64_t i = t >> 6, s = t & 63;
  return s ? (w[i] >> s) | (w[i + 1] << (64 - s)) : w[i];
}
int main(int argc, char **argv) {
  N = strtoull(argv[2], 0, 10);
  uint64_t nw = (N + 63) / 64 + 2; w = calloc(nw, 8);
  FILE *f = fopen(argv[1], "rb"); fread(w, 1, (N + 7) / 8, f); fclose(f);
  // 1. balance and random walk
  long long S = 0, mx = 0, mn = 0; uint64_t ones = 0;
  for (uint64_t t = 0; t < N; t++) { int b = bit(t); ones += b; S += b ? 1 : -1; if (S > mx) mx = S; if (S < mn) mn = S; }
  printf("[balance] N=%llu ones=%llu freq=%.8f  S_N=%lld (sd %.0f)  max=%lld min=%lld\n", (unsigned long long)N,
         (unsigned long long)ones, (double)ones / N, S, sqrt((double)N), mx, mn);
  // 2. runs
  uint64_t runs[64] = {0}; uint64_t len = 1;
  for (uint64_t t = 1; t < N; t++) { if (bit(t) == bit(t - 1)) len++; else { runs[len < 63 ? len : 63]++; len = 1; } }
  printf("[runs] length: observed / expected (N/2^(L+2))\n");
  for (int L = 1; L <= 32; L++) printf("  L=%2d %12llu %14.1f\n", L, (unsigned long long)runs[L], (double)N / pow(2, L + 2));
  // 3. subword complexity p(k): number of distinct length-k factors
  printf("[subwords] k: distinct / expected-for-random / 2^k\n");
  for (int k = 1; k <= 32; k++) {
    uint64_t sz = 1ULL << k; uint64_t *bm = calloc((sz + 63) / 64, 8); uint64_t cnt = 0;
    uint64_t mask = k == 64 ? ~0ULL : (1ULL << k) - 1;
    for (uint64_t t = 0; t + k <= N; t++) { uint64_t v = word_at(t) & mask; if (!((bm[v >> 6] >> (v & 63)) & 1)) { bm[v >> 6] |= 1ULL << (v & 63); cnt++; } }
    double M = (double)(N - k + 1), ex = sz * (1 - exp(-M / sz));
    printf("  k=%2d %12llu %16.1f %12llu\n", k, (unsigned long long)cnt, ex, (unsigned long long)sz);
    free(bm); fflush(stdout);
  }
  // 4. autocorrelation, lags 1..2048 over the first 2^28 bits (normalised; sd ~ 2^-14 = 6.1e-5)
  uint64_t NA = N < (1ULL << 28) ? N : (1ULL << 28); double worst = 0; int wl = 0; int over4 = 0;
  for (int l = 1; l <= 2048; l++) {
    uint64_t diff = 0, M = (NA - l) / 64;
    for (uint64_t i = 0; i < M; i++) diff += __builtin_popcountll(w[i] ^ word_at(i * 64 + l));
    double cor = 1 - 2.0 * diff / (M * 64.0), z = cor * sqrt(M * 64.0);
    if (fabs(z) > fabs(worst)) { worst = z; wl = l; } if (fabs(z) > 4) over4++;
  }
  printf("[autocorr] lags 1..2048 on 2^28 bits: max |z| = %.2f at lag %d; lags with |z|>4: %d (random: max|z| ~ 3.5)\n", worst, wl, over4);
  // 5. Berlekamp-Massey linear complexity profile over GF(2), first NB bits
  uint64_t NB = argc > 3 ? strtoull(argv[3], 0, 10) : (1 << 18);
  uint64_t BW = NB / 64 + 2;
  uint64_t *C = calloc(BW, 8), *B = calloc(BW, 8), *T = calloc(BW, 8);
  // store s reversed so that discrepancy = parity(C & window)
  C[0] = B[0] = 1; long L = 0, m = -1; long maxdev = 0; long sumabs = 0;
  // naive discrepancy: d = s_n + sum_{i=1..L} C_i s_{n-i}
  uint64_t *R = calloc(BW + 2, 8);   // R bit j = s_{NB-1-j}
  for (uint64_t j = 0; j < NB; j++) if (bit(NB - 1 - j)) R[j >> 6] |= 1ULL << (j & 63);
  for (uint64_t n = 0; n < NB; n++) {
    uint64_t base = NB - 1 - n; uint64_t acc = 0;   // d = sum_{i=0..L} C_i s_{n-i} = sum C_i R_{base+i}
    for (long i = 0; i <= L / 64; i++) {
      uint64_t t = base + 64 * i, wi = t >> 6, sb = t & 63;
      uint64_t r = sb ? (R[wi] >> sb) | (R[wi + 1] << (64 - sb)) : R[wi];
      uint64_t c = C[i]; if (i == L / 64) c &= (L % 64 == 63) ? ~0ULL : ((1ULL << (L % 64 + 1)) - 1);
      acc ^= r & c;
    }
    int d = __builtin_parityll(acc);
    if (d) {
      memcpy(T, C, BW * 8);
      long sh = n - m;  // C ^= B << sh
      long ws = sh >> 6, bs = sh & 63;
      for (long i = BW - 1; i >= ws; i--) {
        uint64_t v = B[i - ws] << bs; if (bs && i - ws - 1 >= 0) v |= B[i - ws - 1] >> (64 - bs);
        C[i] ^= v;
      }
      if (2 * L <= (long)n) { L = n + 1 - L; m = n; memcpy(B, T, BW * 8); }
    }
    long dev = L - (long)((n + 2) / 2); if (labs(dev) > maxdev) maxdev = labs(dev); sumabs += labs(dev);
  }
  printf("[BM] first %llu bits: linear complexity L=%ld (random: n/2=%llu), max |L(n)-(n+1)/2| over profile = %ld, mean |dev| = %.3f\n",
         (unsigned long long)NB, L, (unsigned long long)NB / 2, maxdev, (double)sumabs / NB);
  return 0;
}
