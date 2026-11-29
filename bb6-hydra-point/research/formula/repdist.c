// Where do repeated k-bit windows come from?  Among windows starting in [S, S+M) (M <= 2^28), pack (window<<28 | pos),
// sort, and histogram the distances between equal windows by log2(distance).  Usage: repdist FILE NBITS S K
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static uint64_t *w;
static inline uint64_t word_at(uint64_t t) { uint64_t i = t >> 6, s = t & 63; return s ? (w[i] >> s) | (w[i + 1] << (64 - s)) : w[i]; }
static int cmp(const void *a, const void *b) { uint64_t x = *(uint64_t *)a, y = *(uint64_t *)b; return x < y ? -1 : x > y; }
int main(int argc, char **argv) {
  uint64_t N = strtoull(argv[2], 0, 10), S = strtoull(argv[3], 0, 10); int K = atoi(argv[4]);
  uint64_t M = 1ULL << 28;
  w = calloc(N / 64 + 2, 8); FILE *f = fopen(argv[1], "rb"); fread(w, 1, N / 8, f); fclose(f);
  uint64_t *a = malloc(M * 8), mask = (1ULL << K) - 1;
  for (uint64_t t = 0; t < M; t++) a[t] = ((word_at(S + t) & mask) << 28) | t;
  qsort(a, M, 8, cmp);
  uint64_t hist[30] = {0}, pairs = 0;
  for (uint64_t i = 0; i < M; ) {
    uint64_t j = i; while (j < M && (a[j] >> 28) == (a[i] >> 28)) j++;
    for (uint64_t x = i; x < j; x++) for (uint64_t y = x + 1; y < j; y++) {
      uint64_t d = (a[y] & (M - 1)) - (a[x] & (M - 1)); hist[63 - __builtin_clzll(d)]++; pairs++; }
    i = j;
  }
  // expected pairs at distance in [2^b, 2^(b+1)) for random data: sum_{d} (M-d) / 2^K
  printf("K=%d S=%llu pairs=%llu (random %.0f)\n", K, (unsigned long long)S, (unsigned long long)pairs, (double)M * (M - 1) / 2 / (double)(1ULL << K));
  for (int b = 0; b < 28; b++) {
    double lo = (double)(1ULL << b), hi = (double)(1ULL << (b + 1)) - 1, n = hi - lo + 1;
    double ex = (n * M - (lo + hi) * n / 2) / (double)(1ULL << K);
    printf("  d in [2^%2d,2^%2d): %9llu  expected %11.1f  z %6.2f\n", b, b + 1, (unsigned long long)hist[b], ex, (hist[b] - ex) / (ex > 0 ? __builtin_sqrt(ex) : 1));
  }
  return 0;
}
