// distinct k-factors of a packed bit file for k = K0..K1 (bitmap), plus number of repeated 48/56/64-bit windows
// among the first 2^28 positions (sort).  Usage: subword FILE NBITS K0 K1
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static uint64_t *w;
static inline uint64_t word_at(uint64_t t) { uint64_t i = t >> 6, s = t & 63; return s ? (w[i] >> s) | (w[i + 1] << (64 - s)) : w[i]; }
static int cmp(const void *a, const void *b) { uint64_t x = *(uint64_t *)a, y = *(uint64_t *)b; return x < y ? -1 : x > y; }
int main(int argc, char **argv) {
  uint64_t N = strtoull(argv[2], 0, 10); int K0 = atoi(argv[3]), K1 = atoi(argv[4]);
  w = calloc(N / 64 + 2, 8); FILE *f = fopen(argv[1], "rb"); fread(w, 1, N / 8, f); fclose(f);
  for (int k = K0; k <= K1; k++) {
    uint64_t sz = 1ULL << k, *bm = calloc(sz / 64 + 1, 8), cnt = 0, mask = (1ULL << k) - 1;
    for (uint64_t t = 0; t + 64 <= N; t++) { uint64_t v = word_at(t) & mask; uint64_t b = 1ULL << (v & 63); if (!(bm[v >> 6] & b)) { bm[v >> 6] |= b; cnt++; } }
    printf("k=%d distinct=%llu\n", k, (unsigned long long)cnt); fflush(stdout); free(bm);
  }
  if (argc > 5) return 0;
  uint64_t M = 1ULL << 28; uint64_t *a = malloc(M * 8);
  for (int k = 40; k <= 64; k += 8) {
    uint64_t mask = k == 64 ? ~0ULL : (1ULL << k) - 1;
    for (uint64_t t = 0; t < M; t++) a[t] = word_at(t) & mask;
    qsort(a, M, 8, cmp); uint64_t rep = 0; for (uint64_t t = 1; t < M; t++) rep += a[t] == a[t - 1];
    printf("windows of %d bits among first 2^28 positions: repeats=%llu (random ~%.3g)\n", k, (unsigned long long)rep, (double)M * (M - 1) / 2 / (double)(mask) );
    fflush(stdout);
  }
  return 0;
}
