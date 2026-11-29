// leafasm_test: the generated assembly leaves (gen_leafasm.py) against ll2_A (bit-exact: random, all-ones, short and
// zero inputs), then timed as a dependent chain next to leafbench's best C leaf (v_rec2's algorithm, here via ll2_A
// for reference only). Build with -DLL2_TB=13 (HIT = LL2_T[13], T10 = LL2_T[10]).
//   leafasm_test [seconds]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ll_kern2.h"
void leaf16_asm(uint64_t *O, const uint64_t *X, const uint16_t *LOW, const uint32_t *HIT, const uint32_t *T10);
void leaf16_asm_i(uint64_t *O, const uint64_t *X, const uint16_t *LOW, const uint32_t *HIT, const uint32_t *T10);
static uint16_t LOW[2 << 13];
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  double secs = argc > 1 ? atof(argv[1]) : 0.5;
  ll2_init();
  for (uint32_t s = 0; s < (2u << 13); s++) LOW[s] = (uint16_t)(LL2_T[13][s & 8191] & 8191);
  void (*F[2])(uint64_t *, const uint64_t *, const uint16_t *, const uint32_t *, const uint32_t *) = {leaf16_asm, leaf16_asm_i};
  const char *nm[2] = {"asm, sequential", "asm, chain interleaved with the multiply"};
  uint64_t X[18], O[32], R[LL2_MAXN];
  for (int f = 0; f < 2; f++) {
    uint64_t x = 0x2545f4914f6cdd1dull; int bad = 0, cases = argc > 2 ? atoi(argv[2]) : 20000;
    for (int it = 0; it < cases; it++) {
      for (int i = 0; i < 16; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; X[i] = it % 5 == 0 ? ~0ull : x; }
      if (it % 7 == 1) for (int i = 8; i < 16; i++) X[i] = 0;
      if (it % 11 == 2) memset(X, 0, 16 * 8);
      if (it % 13 == 3) { memset(X, 0, 16 * 8); X[0] = x & 0xff; }
      memset(O, 0xa5, sizeof O);
      F[f](O, X, LOW, LL2_T[13], LL2_T[10]);
      size_t rn = ll2_A(R, X, 16, 16);
      for (int i = (int)rn; i < 26; i++) R[i] = 0;
      if (memcmp(O, R, 26 * 8)) { if (bad < 3) fprintf(stderr, "%s: mismatch at case %d\n", nm[f], it); bad++; }
    }
    for (int i = 0; i < 16; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; X[i] = x; }
    long it = 0; double t0 = now();
    do { for (int j = 0; j < 1000; j++) { F[f](O, X, LOW, LL2_T[13], LL2_T[10]); memcpy(X, O, 16 * 8); X[15] |= 1ull << 63; } it += 1000; } while (now() - t0 < secs);
    printf("%-42s %d mismatches in %d cases; dependent %.3f us/block\n", nm[f], bad, cases, (now() - t0) / it * 1e6);
  }
  return 0;
}
