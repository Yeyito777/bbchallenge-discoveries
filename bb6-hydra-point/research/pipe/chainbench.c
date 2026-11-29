// chainbench: the leaf's chain alone (c = 16: 26 passes of 39 steps + one of 10, 13-bit table rounds), as the classic
// rounds t = (t >> 13) 3^13 + T[t & m] and as the lead's index recurrence (s' = u' + Tlo[s] on the chain: one load,
// one add; Thi, the MADD, hi and the next u off it). Between passes the next input is w' = (A + h) mod 2^39, with A
// known a pass earlier (here A_{p+1} = mix(h_{p-1})), as in the real leaf. Both forms must give the same h; timed as
// a dependent chain (each call's output is the next call's input).   chainbench [seconds]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define B 13
#define M ((1u << B) - 1)
#define C13 1594323ull                         // 3^13
#define M39 ((1ull << 39) - 1)
static uint32_t THI[1u << B];                  // H^13(i), i < 2^13
static uint16_t TLO[2u << B];                  // H^13(s mod 2^13) mod 2^13, s < 2^14 (unmasked index)
static uint32_t T10[1u << 10];                 // H^10(i), i < 2^10
static uint64_t H(uint64_t t, int b) { for (int i = 0; i < b; i++) t += t >> 1; return t; }
static inline uint64_t mixA(uint64_t h) { return (h * 0x9e3779b97f4a7c15ull >> 7) & M39; }

// classic: w -> three rounds -> h; w' = (A + h) mod 2^39
static uint64_t chain_classic(uint64_t w) {
  uint64_t hp = w ^ 0x1234567ull, h = 0;
  for (int p = 0; p < 26; p++) {
    uint64_t t = w;
    t = (t >> B) * C13 + THI[t & M]; t = (t >> B) * C13 + THI[t & M]; t = (t >> B) * C13 + THI[t & M];
    h = t;
    uint64_t A = mixA(hp); hp = h;
    w = (A + h) & M39;
  }
  return (w >> 10) * 59049ull + T10[w & 1023];          // the last 10 steps
}
// the index recurrence: s on the chain, everything else off it
static uint64_t chain_su(uint64_t w) {
  uint64_t hp = w ^ 0x1234567ull;
  uint64_t s = w & M, hi = w >> B, u = (hi * C13) & M;  // round 0's s, hi, and u for round 1
  for (int p = 0; p < 26; p++) {
    // round 0: s1 = u1 + Tlo[s0]; off chain: t1 = hi0 3^13 + Thi[s0 & m], hi1, u2
    uint64_t s1 = u + TLO[s];
    uint64_t t1 = hi * C13 + THI[s & M], hi1 = t1 >> B, u2 = (hi1 * C13) & M;
    uint64_t s2 = u2 + TLO[s1];
    uint64_t t2 = hi1 * C13 + THI[s1 & M], hi2 = t2 >> B, u3 = (hi2 * C13) & M;
    uint64_t h = hi2 * C13 + THI[s2 & M];                // the pass's output, off the chain
    uint64_t A = mixA(hp); hp = h;
    s = ((A + u3) & M) + TLO[s2];                       // next pass's first index, = (A + h) mod 2^13 (unmasked)
    uint64_t w2 = (A + h) & M39;
    hi = w2 >> B; u = (hi * C13) & M;
  }
  uint64_t wl = ((hi << B) | (s & M));                  // = the last w (s is congruent to it mod 2^13)
  return (wl >> 10) * 59049ull + T10[wl & 1023];
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  double secs = argc > 1 ? atof(argv[1]) : 1.0;
  for (uint32_t i = 0; i < (1u << B); i++) THI[i] = (uint32_t)H(i, B);
  for (uint32_t s = 0; s < (2u << B); s++) TLO[s] = (uint16_t)(THI[s & M] & M);
  for (uint32_t i = 0; i < 1024; i++) T10[i] = (uint32_t)H(i, 10);
  // the recurrence against the classic rounds, and the classic rounds against literal steps
  uint64_t x = 0x2545f4914f6cdd1dull; int bad = 0;
  for (int it = 0; it < 200000; it++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; uint64_t w = x & M39; bad += chain_classic(w) != chain_su(w); }
  for (int it = 0; it < 2000; it++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; uint64_t w = x & M39, t = w;
    t = (t >> B) * C13 + THI[t & M]; t = (t >> B) * C13 + THI[t & M]; t = (t >> B) * C13 + THI[t & M]; bad += t != H(w, 39); }
  printf("mismatches %d (200,000 chains, recurrence vs classic; 2,000 passes, classic vs literal steps)\n", bad);
  uint64_t (*F[2])(uint64_t) = {chain_classic, chain_su}; const char *nm[2] = {"classic rounds", "index recurrence (lead)"};
  for (int f = 0; f < 2; f++) {
    uint64_t w = 0x123456789ull; long it = 0; double t0 = now();
    do { for (int j = 0; j < 1000; j++) w = F[f](w & M39) + 1; it += 1000; } while (now() - t0 < secs);
    double us = (now() - t0) / it * 1e6;
    printf("%-26s %.3f us per block (79 table rounds: %.2f ns per round) [%llu]\n", nm[f], us, us * 1e3 / 79, (unsigned long long)w);
  }
  return 0;
}
