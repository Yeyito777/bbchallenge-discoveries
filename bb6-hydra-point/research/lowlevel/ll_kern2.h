// LOWLEVEL bottom kernel v2: H^(64K)(x) for small K by 40-step passes on a sliding bit offset.
//
// Represent x = R >> off (R a limb array, off < 64, bits of R below off are ignored). One pass of k <= 40 steps:
//   h   = H^k(x mod 2^k)                      (x mod 2^k = bits [off, off+k) of R; < 2^63.4 after, one word)
//   off += k;  if off >= 64: drop R[0], off -= 64
//   R   = (R with bits below off cleared) * 3^k + (h << off)      => new x = R >> off = (x >> k) * 3^k + h
// exact by H^k(2^k s + r) = 3^k s + H^k(r). 64K steps shift off by exactly K limbs, so the result ends aligned.
// No per-limb shift: each pass is one in-place mul_1 by 3^k (MULX + one ADC chain on x86-64, MUL/UMULH/ADCS on arm64).
// The leaf of the next pass only needs the two lowest new limbs, so it is computed before the rest of the pass
// and its ~25-cycle dependency chain overlaps the multiply loop.
#ifndef LL_KERN2_H
#define LL_KERN2_H
#include <stdint.h>
#include <string.h>
#include <stddef.h>
typedef unsigned __int128 ll2_u128;
typedef uint64_t ll2_limb;

#ifndef LL2_TB
#define LL2_TB 10
#endif
#define LL2_TN (1u << LL2_TB)
#define LL2_MAXN 1024                                 // max limbs of input + growth (K <= ~300)
static const uint64_t LL2_P3[41] = {1ULL,3ULL,9ULL,27ULL,81ULL,243ULL,729ULL,2187ULL,6561ULL,19683ULL,59049ULL,177147ULL,531441ULL,
  1594323ULL,4782969ULL,14348907ULL,43046721ULL,129140163ULL,387420489ULL,1162261467ULL,3486784401ULL,10460353203ULL,31381059609ULL,
  94143178827ULL,282429536481ULL,847288609443ULL,2541865828329ULL,7625597484987ULL,22876792454961ULL,68630377364883ULL,
  205891132094649ULL,617673396283947ULL,1853020188851841ULL,5559060566555523ULL,16677181699666569ULL,50031545098999707ULL,
  150094635296999121ULL,450283905890997363ULL,1350851717672992089ULL,4052555153018976267ULL,12157665459056928801ULL};
static uint32_t LL2_T[LL2_TB + 1][LL2_TN];            // LL2_T[b][r] = H^b(r), r < 2^b

static void ll2_init(void) {
  for (int b = 0; b <= LL2_TB; b++)
    for (uint32_t r = 0; r < (1u << b); r++) { uint64_t t = r; for (int i = 0; i < b; i++) t += t >> 1; LL2_T[b][r] = (uint32_t)t; }
}

// H^k(r), r < 2^k, k <= 40 (all values stay below 2^63.4)
static inline __attribute__((always_inline)) uint64_t ll2_leaf(uint64_t t, int k) {
  if (k == 40) {
#if LL2_TB == 10
    t = (t >> 10) * 59049 + LL2_T[10][t & 1023]; t = (t >> 10) * 59049 + LL2_T[10][t & 1023];
    t = (t >> 10) * 59049 + LL2_T[10][t & 1023]; t = (t >> 10) * 59049 + LL2_T[10][t & 1023];
    return t;
#endif
  }
  int i = 0;
  for (; i + LL2_TB <= k; i += LL2_TB) t = (t >> LL2_TB) * LL2_P3[LL2_TB] + LL2_T[LL2_TB][t & (LL2_TN - 1)];
  int b = k - i;
  if (b) t = (t >> b) * LL2_P3[b] + LL2_T[b][t & ((1u << b) - 1)];
  return t;
}

// p[0..n) = p[0..n) * C + cin, in place; returns the carry-out limb
static inline ll2_limb ll2_mul1c(ll2_limb *p, size_t n, uint64_t C, ll2_limb cin) {
#if defined(__x86_64__) && defined(__BMI2__) && !defined(LL2_PORTABLE)
  if (!n) return cin;
  ll2_limb lo, h1, h0 = cin;
  size_t cnt = n >> 1;
  if (n & 1) {
    __asm__ volatile("mulx (%[p]), %[lo], %[h1]\n\t"
            "add %[h0], %[lo]\n\t"
            "adc $0, %[h1]\n\t"
            "mov %[lo], (%[p])\n\t"
            : [lo] "=&r"(lo), [h1] "=&r"(h1) : [p] "r"(p), [h0] "r"(h0), "d"(C) : "cc", "memory");
    h0 = h1; p++;
    if (!cnt) return h0;
  }
  // y_i = lo_i + hi_{i-1} + CF: one carry chain through CF (lea/mov/mulx/dec leave CF alone)
  __asm__ volatile(
      "clc\n\t"
      "1:\n\t"
      "mulx (%[p]), %[lo], %[h1]\n\t"
      "adc %[h0], %[lo]\n\t"
      "mov %[lo], (%[p])\n\t"
      "mulx 8(%[p]), %[lo], %[h0]\n\t"
      "adc %[h1], %[lo]\n\t"
      "mov %[lo], 8(%[p])\n\t"
      "lea 16(%[p]), %[p]\n\t"
      "dec %[cnt]\n\t"
      "jnz 1b\n\t"
      "adc $0, %[h0]\n\t"
      : [p] "+r"(p), [cnt] "+r"(cnt), [lo] "=&r"(lo), [h0] "+&r"(h0), [h1] "=&r"(h1)
      : "d"(C) : "cc", "memory");
  return h0;
#elif defined(__aarch64__) && !defined(LL2_PORTABLE)
  // 4 limbs per iteration: 8 independent MUL/UMULH, then one ADDS/ADCS/ADCS/ADCS/ADC carry chain (LDP/STP)
  ll2_limb c = cin;
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    ll2_limb l0, l1, l2, l3, u0, u1, u2, u3, a0, a1, a2, a3;
    __asm__("ldp %[a0], %[a1], [%[p]]\n\t"
            "ldp %[a2], %[a3], [%[p], #16]\n\t"
            "mul %[l0], %[a0], %[C]\n\t"
            "umulh %[u0], %[a0], %[C]\n\t"
            "mul %[l1], %[a1], %[C]\n\t"
            "umulh %[u1], %[a1], %[C]\n\t"
            "mul %[l2], %[a2], %[C]\n\t"
            "umulh %[u2], %[a2], %[C]\n\t"
            "mul %[l3], %[a3], %[C]\n\t"
            "umulh %[u3], %[a3], %[C]\n\t"
            "adds %[l0], %[l0], %[c]\n\t"
            "adcs %[l1], %[l1], %[u0]\n\t"
            "adcs %[l2], %[l2], %[u1]\n\t"
            "adcs %[l3], %[l3], %[u2]\n\t"
            "adc %[c], %[u3], xzr\n\t"
            "stp %[l0], %[l1], [%[p]]\n\t"
            "stp %[l2], %[l3], [%[p], #16]\n\t"
            : [l0] "=&r"(l0), [l1] "=&r"(l1), [l2] "=&r"(l2), [l3] "=&r"(l3), [u0] "=&r"(u0), [u1] "=&r"(u1),
              [u2] "=&r"(u2), [u3] "=&r"(u3), [a0] "=&r"(a0), [a1] "=&r"(a1), [a2] "=&r"(a2), [a3] "=&r"(a3), [c] "+r"(c)
            : [p] "r"(p + i), [C] "r"(C) : "cc", "memory");
  }
  for (; i < n; i++) { ll2_u128 t = (ll2_u128)p[i] * C + c; p[i] = (ll2_limb)t; c = (ll2_limb)(t >> 64); }
  return c;
#else
  ll2_limb c = cin;
  for (size_t i = 0; i < n; i++) { ll2_u128 t = (ll2_u128)p[i] * C + c; p[i] = (ll2_limb)t; c = (ll2_limb)(t >> 64); }
  return c;
#endif
}

// out = H^(64K)(in), in has n limbs (any n, leading zeros allowed). out may alias in. Returns the normalized length.
// out needs room for the result (n + ceil(0.585 K) + 1 limbs).
static size_t ll2_A(ll2_limb *out, const ll2_limb *in, size_t n, uint64_t K) {
  ll2_limb buf[LL2_MAXN + 4];
  while (n && !in[n - 1]) n--;
  if (!n) return 0;
  if (n + K + 4 > LL2_MAXN) __builtin_trap();
  memcpy(buf, in, n * sizeof(ll2_limb));
  buf[n] = 0; buf[n + 1] = 0;
  ll2_limb *p = buf;
  unsigned off = 0;
  uint64_t steps = 64 * K;
  int k = steps >= 40 ? 40 : (int)steps;
  uint64_t h = ll2_leaf(p[0] & ((1ULL << k) - 1), k);
  while (steps) {
    const uint64_t C = LL2_P3[k];
    steps -= (uint64_t)k;
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { p++; n--; o2 -= 64; }               // the old low limb held only bits below the new offset
    if (n < 2) { p[n] = 0; p[n + 1] = 0; }              // (n can be 0 or 1 here: zero-pad so the peel below is uniform)
    ll2_limb r0 = o2 ? p[0] & ~((1ULL << o2) - 1) : p[0];
    ll2_limb hl = (ll2_limb)h << o2, hh = o2 ? (ll2_limb)(h >> (64 - o2)) : 0;
    ll2_u128 t0 = (ll2_u128)r0 * C + hl;
    ll2_u128 t1 = (ll2_u128)p[1] * C + (ll2_limb)(t0 >> 64) + hh;
    ll2_limb y0 = (ll2_limb)t0, y1 = (ll2_limb)t1;
    // leaf of the next pass from y0, y1 (bits [o2, o2+k') of the new R)
    int k2 = steps >= 40 ? 40 : (int)steps;
    uint64_t hn = 0;
    if (k2) { ll2_u128 w = ((ll2_u128)y1 << 64 | y0) >> o2; hn = ll2_leaf((uint64_t)w & ((1ULL << k2) - 1), k2); }
    p[0] = y0; p[1] = y1;
    size_t m = n < 2 ? 2 : n;
    p[m] = ll2_mul1c(p + 2, m - 2, C, (ll2_limb)(t1 >> 64));
    n = m + 1;
    while (n && !p[n - 1]) n--;
    p[n] = 0; p[n + 1] = 0;
    off = o2; h = hn; k = k2;
  }
  // off == 0 here (64K bits consumed); result is p[0..n)
  memmove(out, p, n * sizeof(ll2_limb));
  return n;
}
#endif
