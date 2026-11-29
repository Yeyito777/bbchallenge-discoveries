// Good's serial test (overlapping k-words, d psi^2 = psi_k^2 - psi_{k-1}^2 ~ chi^2 with 2^(k-1) dof) for k=K0..K1
// on a segment [S, S+M) of a packed bit file; also distinct k-word count.  Usage: serial FILE NBITS S M K0 K1
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
static uint64_t *w;
static inline uint64_t word_at(uint64_t t) { uint64_t i = t >> 6, s = t & 63; return s ? (w[i] >> s) | (w[i + 1] << (64 - s)) : w[i]; }
static double psi2(uint64_t S, uint64_t M, int k, uint64_t *distinct) {
  uint64_t sz = 1ULL << k, mask = sz - 1; uint32_t *cnt = calloc(sz, 4);
  for (uint64_t t = S; t < S + M; t++) cnt[word_at(t) & mask]++;   // cyclic-free: windows start in [S,S+M)
  double E = (double)M / sz, s = 0; uint64_t d = 0;
  for (uint64_t v = 0; v < sz; v++) { double x = cnt[v] - E; s += x * x; d += cnt[v] > 0; }
  free(cnt); *distinct = d; return s / E;
}
int main(int argc, char **argv) {
  uint64_t N = strtoull(argv[2], 0, 10), S = strtoull(argv[3], 0, 10), M = strtoull(argv[4], 0, 10); int K0 = atoi(argv[5]), K1 = atoi(argv[6]);
  w = calloc(N / 64 + 2, 8); FILE *f = fopen(argv[1], "rb"); fread(w, 1, N / 8, f); fclose(f);
  if (S + M + 64 > N) M = N - 64 - S;
  uint64_t d; double prev = psi2(S, M, K0 - 1, &d);
  for (int k = K0; k <= K1; k++) {
    double p = psi2(S, M, k, &d); double dof = (double)(1ULL << (k - 1));
    printf("k=%d  dpsi2=%.1f  dof=%.0f  z=%.2f  distinct=%llu\n", k, p - prev, dof, (p - prev - dof) / sqrt(2 * dof), (unsigned long long)d);
    prev = p; fflush(stdout);
  }
  return 0;
}
