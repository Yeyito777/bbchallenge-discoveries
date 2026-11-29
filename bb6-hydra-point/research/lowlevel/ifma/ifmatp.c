// Zen 4 / AVX-512 IFMA: throughput of vpmadd52luq/huq on zmm (8 independent accumulator chains) vs mulx.
#include <immintrin.h>
#include <stdio.h>
#include <stdint.h>
#include <x86intrin.h>
int main(void) {
  __m512i a = _mm512_set1_epi64(0x000f123456789abcULL), b = _mm512_set1_epi64(0x000e987654321fedULL);
  __m512i c[8]; for (int i = 0; i < 8; i++) c[i] = _mm512_set1_epi64(i);
  long n = 100000000;
  uint64_t t0 = __rdtsc();
  for (long i = 0; i < n; i++) {
#pragma GCC unroll 8
    for (int j = 0; j < 8; j++) c[j] = (j & 1) ? _mm512_madd52hi_epu64(c[j], a, b) : _mm512_madd52lo_epu64(c[j], a, b);
  }
  uint64_t t1 = __rdtsc();
  __m512i s = c[0]; for (int j = 1; j < 8; j++) s = _mm512_add_epi64(s, c[j]);
  printf("zmm IFMA: %.3f TSC ticks per instruction (%lld)\n", (double)(t1 - t0) / (n * 8.0), (long long)_mm512_reduce_add_epi64(s));
  __m256i A = _mm256_set1_epi64x(0x000f123456789abcULL), Bv = _mm256_set1_epi64x(0x000e987654321fedULL), C[8];
  for (int i = 0; i < 8; i++) C[i] = _mm256_set1_epi64x(i);
  t0 = __rdtsc();
  for (long i = 0; i < n; i++) {
#pragma GCC unroll 8
    for (int j = 0; j < 8; j++) C[j] = (j & 1) ? _mm256_madd52hi_epu64(C[j], A, Bv) : _mm256_madd52lo_epu64(C[j], A, Bv);
  }
  t1 = __rdtsc();
  __m256i S = C[0]; for (int j = 1; j < 8; j++) S = _mm256_add_epi64(S, C[j]);
  printf("ymm IFMA: %.3f TSC ticks per instruction (%lld)\n", (double)(t1 - t0) / (n * 8.0), (long long)_mm256_extract_epi64(S, 0));
  uint64_t x = 0x9e3779b97f4a7c15ULL, acc[8] = {1,2,3,4,5,6,7,8};
  t0 = __rdtsc();
  for (long i = 0; i < n; i++) {
#pragma GCC unroll 8
    for (int j = 0; j < 8; j++) { unsigned long long hi; acc[j] += _mulx_u64(acc[j] | 1, x, &hi) ^ hi; }
  }
  t1 = __rdtsc();
  printf("mulx (dep chains): %.3f ticks/op (%lu)\n", (double)(t1 - t0) / (n * 8.0), (unsigned long)(acc[0] + acc[7]));
  return 0;
}
