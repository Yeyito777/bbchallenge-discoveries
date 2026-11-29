// leafbench: the c = 16 leaf (H^1024 of 16 limbs, ll2_A's 40-step passes) in variants that isolate the lead's suspects,
// each checked against ll2_A on random, all-ones and short inputs, and timed two ways: independent calls (as
// pipe_leaf_bench) and a dependent chain (the low 16 limbs of each output are the next input, as on stage 0).
//   (a) store-to-load forwarding: SC = one LDR/STR per limb (multiply loop and the two peeled limbs); AL = LDP/STP only
//       on 16-byte-aligned pairs of the buffer (one scalar limb first when q is odd)
//   (b) branches: NN = no normalization loop, lengths from the worst case (zero limbs are just multiplied)
//   (c) glue on the chain: CS = the 26 passes fully unrolled, so every offset, shift and mask is a constant
//   leafbench [seconds per variant] [variant index: only that one, dependent chain only (for perf stat)]
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ll_kern2.h"
typedef uint64_t limb;
#ifndef KP
#define KP 40                        // steps per pass (LL2_TB 10: 40 = 4 rounds; LL2_TB 12: 36 = 3; LL2_TB 13: 39 = 3)
#endif
#define NPASS ((64 * 16 + KP - 1) / KP)
#define C16 16
#define PN16 26
#define BUFN 64

static inline __attribute__((always_inline)) limb ldr1(const limb *p) {
#if defined(__aarch64__)
  limb v; __asm__ volatile("ldr %0, [%1]" : "=r"(v) : "r"(p) : "memory"); return v;
#else
  return *(const volatile limb *)p;
#endif
}
static inline __attribute__((always_inline)) void str1(limb *p, limb v) {
#if defined(__aarch64__)
  __asm__ volatile("str %0, [%1]" : : "r"(v), "r"(p) : "memory");
#else
  *(volatile limb *)p = v;
#endif
}
// p[0..n) = p[0..n) * C + cin, one limb per load and store
static inline __attribute__((always_inline)) limb mul1c_scalar(limb *p, size_t n, uint64_t C, limb cin) {
  limb c = cin;
  for (size_t i = 0; i < n; i++) { ll2_u128 t = (ll2_u128)ldr1(p + i) * C + c; str1(p + i, (limb)t); c = (limb)(t >> 64); }
  return c;
}
// the same with LDP/STP on 16-byte-aligned pairs only
static inline __attribute__((always_inline)) limb mul1c_aligned(limb *p, size_t n, uint64_t C, limb cin) {
  limb c = cin;
  if (n && ((uintptr_t)p & 15)) { ll2_u128 t = (ll2_u128)ldr1(p) * C + c; str1(p, (limb)t); c = (limb)(t >> 64); p++; n--; }
  return ll2_mul1c(p, n, C, c);
}

#define MODE_PAIR 0
#define MODE_SC 1
#define MODE_AL 2
static inline __attribute__((always_inline)) void leaf16(limb *O, const limb *X, const int mode, const int nn, const int cs, const int co) {
  limb buf[BUFN] __attribute__((aligned(64)));
  size_t n = C16;
  if (!nn) { while (n && !X[n - 1]) n--; if (!n) { memset(O, 0, PN16 * sizeof(limb)); return; } }
  memcpy(buf, X, C16 * sizeof(limb)); buf[n] = 0; buf[n + 1] = 0;
  limb *q = buf;
  unsigned off = 0;
  uint64_t steps = 64 * C16;
  int k = KP;
  uint64_t h = ll2_leaf(q[0] & ((1ULL << k) - 1), k);
#define PASS_BODY \
  { \
    const uint64_t C = LL2_P3[k]; \
    steps -= (uint64_t)k; \
    unsigned o2 = off + (unsigned)k; \
    if (o2 >= 64) { q++; n--; o2 -= 64; } \
    if (n < 2) { q[n] = 0; q[n + 1] = 0; } \
    limb l0 = mode != MODE_PAIR ? ldr1(q) : q[0], l1 = mode != MODE_PAIR ? ldr1(q + 1) : q[1]; \
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0; \
    limb hl = (limb)h << o2, hh = o2 ? (limb)(h >> (64 - o2)) : 0; \
    ll2_u128 t0 = (ll2_u128)r0 * C + hl; \
    ll2_u128 t1 = (ll2_u128)l1 * C + (limb)(t0 >> 64) + hh; \
    limb y0 = (limb)t0, y1 = (limb)t1; \
    int k2 = steps >= KP ? KP : (int)steps; \
    uint64_t hn = 0; \
    if (k2) { ll2_u128 w = ((ll2_u128)y1 << 64 | y0) >> o2; hn = ll2_leaf((uint64_t)w & ((1ULL << k2) - 1), k2); } \
    if (mode != MODE_PAIR) { str1(q, y0); str1(q + 1, y1); } else { q[0] = y0; q[1] = y1; } \
    size_t m = co ? 2 : n < 2 ? 2 : n; \
    limb top = mode == MODE_SC ? mul1c_scalar(q + 2, m - 2, C, (limb)(t1 >> 64)) \
             : mode == MODE_AL ? mul1c_aligned(q + 2, m - 2, C, (limb)(t1 >> 64)) : ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64)); \
    q[m] = top; \
    n = m + 1; \
    if (!nn) while (n && !q[n - 1]) n--; \
    q[n] = 0; q[n + 1] = 0; \
    off = o2; h = hn; k = k2; \
  }
  if (cs) {
#pragma GCC unroll 32
    for (int pass = 0; pass < NPASS; pass++) PASS_BODY
  } else {
#pragma GCC unroll 1
    while (steps) PASS_BODY
  }
  while (n && !q[n - 1]) n--;
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < PN16; i++) O[i] = 0;
}
#define V(name, mode, nn, cs) static void name(limb *O, const limb *X) { leaf16(O, X, mode, nn, cs, 0); }
static void v_chain(limb *O, const limb *X) { leaf16(O, X, MODE_PAIR, 1, 1, 1); }   // chain + glue only (wrong result)
#if LL2_TB == 13 && KP == 39
// the per-pass leaf (no normalization, passes unrolled, the number in memory) with the lead's index recurrence for the
// leaf rounds: s' = u' + LOW[s] on the chain; the next pass's input (A + h) mod 2^k, A = (r 3^k) >> o2 before h
static uint16_t LOWr[2 << LL2_TB]; static uint32_t HITr[1 << LL2_TB];
static void rec_init(void) { for (uint32_t i = 0; i < (1u << LL2_TB); i++) HITr[i] = LL2_T[LL2_TB][i];
  for (uint32_t x = 0; x < (2u << LL2_TB); x++) LOWr[x] = (uint16_t)(HITr[x & ((1u << LL2_TB) - 1)] & ((1u << LL2_TB) - 1)); }
#define RM ((1u << LL2_TB) - 1)
#define RC LL2_P3[LL2_TB]
static void v_rec(limb *O, const limb *X) {
  limb buf[BUFN] __attribute__((aligned(64)));
  memcpy(buf, X, C16 * sizeof(limb)); buf[C16] = 0; buf[C16 + 1] = 0;
  limb *q = buf; size_t n = C16; unsigned off = 0; uint64_t steps = 64 * C16;
  uint64_t w0 = q[0] & ((1ull << KP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0;
#pragma GCC unroll 32
  for (int pass = 0; pass < NPASS; pass++) {
    int k = steps >= KP ? KP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= KP ? KP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    uint64_t h;
    if (k == KP) {
#pragma GCC unroll 4
      for (int rr = 0; rr < KP / LL2_TB - 1; rr++) { uint64_t s_ = u + LOWr[s]; uint64_t t_ = hi * RC + HITr[s & RM]; hi = t_ >> LL2_TB; u = (hi * RC) & RM; s = s_; }
      h = hi * RC + HITr[s & RM]; ls = LOWr[s];
    } else h = LL2_T[k][s & ((1u << k) - 1)];
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == KP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < PN16; i++) O[i] = 0;
}
// the same, with the next pass's leaf rounds (h_{p+1}) before pass p's limb multiply in program order
static void v_rec2(limb *O, const limb *X) {
  limb buf[BUFN] __attribute__((aligned(64)));
  memcpy(buf, X, C16 * sizeof(limb)); buf[C16] = 0; buf[C16 + 1] = 0;
  limb *q = buf; size_t n = C16; unsigned off = 0; uint64_t steps = 64 * C16;
  uint64_t w0 = q[0] & ((1ull << KP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0, h;
#define REC_ROUNDS(k_) do { if ((k_) == KP) { \
      _Pragma("GCC unroll 4") for (int rr = 0; rr < KP / LL2_TB - 1; rr++) { uint64_t s_ = u + LOWr[s]; uint64_t t_ = hi * RC + HITr[s & RM]; hi = t_ >> LL2_TB; u = (hi * RC) & RM; s = s_; } \
      h = hi * RC + HITr[s & RM]; ls = LOWr[s]; } else h = LL2_T[(k_) <= LL2_TB ? (k_) : 0][s & ((1ull << ((k_) & 63)) - 1)]; } while (0)
  REC_ROUNDS(KP);
#pragma GCC unroll 32
  for (int pass = 0; pass < NPASS; pass++) {
    int k = steps >= KP ? KP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= KP ? KP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == KP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
      REC_ROUNDS(k2);                                      // h for pass p + 1, before this pass's limb multiply
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < PN16; i++) O[i] = 0;
}
#endif
#if 0
#include "leaf16_gen.h"                       // gen_leaf16.py 13 39 4 8: rounds of 4 / 8 passes, bulk product per round
#include "leaf16_genr.h"                      // gen_leaf16r.py 13 39 1 2 4 8: rows for the bulk, the index recurrence
#endif
V(v_base, MODE_PAIR, 0, 0)      // leafc / ll2_A as today
V(v_sc, MODE_SC, 0, 0)          // (a) scalar loads and stores
V(v_al, MODE_AL, 0, 0)          // (a) pairs aligned to the buffer
V(v_nn, MODE_PAIR, 1, 0)        // (b) no normalization
V(v_cs, MODE_PAIR, 0, 1)        // (c) constant offsets and shifts
V(v_nn_cs, MODE_PAIR, 1, 1)     // (b) + (c)
V(v_sc_nn_cs, MODE_SC, 1, 1)    // (a) + (b) + (c)
V(v_al_nn_cs, MODE_AL, 1, 1)
static const struct { const char *name; void (*f)(limb *, const limb *); } VS[] = {
  {"base (ll2_A as today)", v_base}, {"(a) scalar LDR/STR", v_sc}, {"(a) pairs aligned to the buffer", v_al},
  {"(b) no normalization, worst-case lengths", v_nn}, {"(c) passes unrolled, constant shifts", v_cs},
  {"(b)+(c)", v_nn_cs}, {"(a scalar)+(b)+(c)", v_sc_nn_cs}, {"(a aligned)+(b)+(c)", v_al_nn_cs},
  {"chain only: leaf rounds + glue, no limb multiply", v_chain},
#if LL2_TB == 13 && KP == 39
  {"per pass + index recurrence (b)+(c)+rec", v_rec},
  {"same, next pass's rounds before the limb multiply", v_rec2},
#endif
};

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
  double secs = argc > 1 ? atof(argv[1]) : 1.0; int only = argc > 2 ? atoi(argv[2]) : -1;
  printf("LL2_TB %d, %d steps per pass, %d passes\n", LL2_TB, KP, NPASS);
  ll2_init();
#if LL2_TB == 13 && KP == 39
  rec_init();
#endif
  limb X[C16 + 2], O[PN16 + 8], R[LL2_MAXN];
  if (only >= 0) {
    for (int i = 0; i < C16; i++) X[i] = 0x9e3779b97f4a7c15ull * (i + 1);
    long it = 0; double t0 = now();
    do { for (int j = 0; j < 1000; j++) { VS[only].f(O, X); memcpy(X, O, C16 * sizeof(limb)); X[C16 - 1] |= 1ull << 63; } it += 1000; } while (now() - t0 < secs);
    printf("%s: dependent %.3f us/block, %ld blocks\n", VS[only].name, (now() - t0) / it * 1e6, it);
    return 0;
  }
  for (size_t v = 0; v < sizeof VS / sizeof VS[0]; v++) {
    uint64_t x = 0x2545f4914f6cdd1dull; int bad = 0;
    for (int it = 0; it < 20000; it++) {
      for (int i = 0; i < C16; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; X[i] = it % 5 == 0 ? ~0ull : x; }
      if (it % 7 == 1) for (int i = C16 / 2; i < C16; i++) X[i] = 0;
      if (it % 11 == 2) memset(X, 0, C16 * sizeof(limb));
      if (it % 13 == 3) { memset(X, 0, C16 * sizeof(limb)); X[0] = x & 0xff; }
      VS[v].f(O, X);
      size_t rn = ll2_A(R, X, C16, C16);
      for (int i = (int)rn; i < PN16; i++) R[i] = 0;
      bad += memcmp(O, R, PN16 * sizeof(limb)) != 0;
    }
    for (int i = 0; i < C16; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; X[i] = x; }
    long it = 0; double t0 = now();
    do { for (int j = 0; j < 1000; j++) { X[0] += (limb)j; VS[v].f(O, X); __asm__ volatile("" ::: "memory"); } it += 1000; } while (now() - t0 < secs);
    double ind = (now() - t0) / it;
    it = 0; t0 = now();
    do { for (int j = 0; j < 1000; j++) { VS[v].f(O, X); memcpy(X, O, C16 * sizeof(limb)); X[C16 - 1] |= 1ull << 63; } it += 1000; } while (now() - t0 < secs);
    double dep = (now() - t0) / it;
    printf("%-48s %s; independent %.3f us/block, dependent %.3f us/block\n", VS[v].name,
           VS[v].f == v_chain ? "(timing only)" : bad ? "MISMATCHES" : "0 mismatches", ind * 1e6, dep * 1e6);
  }
  return 0;
}
