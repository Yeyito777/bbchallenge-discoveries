// LOWLEVEL bottom kernel, 40-step passes (3^40 < 2^64 fits one word):
//   pass_k(x):  x <- (x >> k) * 3^k + H^k(x mod 2^k),  1 <= k <= 40   (exact: H^k(2^k s + r) = 3^k s + H^k(r))
//   ll40_A(out, in, n, K) = H^(64K)(in): floor(64K/40) passes of 40 steps, then one pass of 64K mod 40.
// The leaf H^k(r), r < 2^k, stays below 2^63.4, so it runs in 64-bit words with an L1 table of 2^LL40_TB entries.
// out may alias in; out needs room for the result plus 2 limbs (n + 0.585K + 3 is enough).
#ifndef LL_KERN40_H
#define LL_KERN40_H
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#if defined(__x86_64__)
#include <x86intrin.h>
#endif
typedef unsigned __int128 ll40_u128;
typedef uint64_t ll40_limb;

#ifndef LL40_TB
#define LL40_TB 10
#endif
#define LL40_TN (1u << LL40_TB)
#define LL40_POW3(j) ((j) >= 40 ? 12157665459056928801ULL : ll40_pow3c(j))
static const uint64_t LL40_P3C[41] = {1ULL,3ULL,9ULL,27ULL,81ULL,243ULL,729ULL,2187ULL,6561ULL,19683ULL,59049ULL,177147ULL,531441ULL,1594323ULL,
  4782969ULL,14348907ULL,43046721ULL,129140163ULL,387420489ULL,1162261467ULL,3486784401ULL,10460353203ULL,31381059609ULL,94143178827ULL,
  282429536481ULL,847288609443ULL,2541865828329ULL,7625597484987ULL,22876792454961ULL,68630377364883ULL,205891132094649ULL,
  617673396283947ULL,1853020188851841ULL,5559060566555523ULL,16677181699666569ULL,50031545098999707ULL,150094635296999121ULL,
  450283905890997363ULL,1350851717672992089ULL,4052555153018976267ULL,12157665459056928801ULL};
#define ll40_pow3c(j) (LL40_P3C[j])
static uint64_t LL40_P3[41];                         // 3^j, j <= 40
static uint32_t LL40_T[LL40_TB + 1][LL40_TN];        // LL40_T[b][r] = H^b(r), r < 2^b

static void ll40_init(void) {
  LL40_P3[0] = 1; for (int j = 1; j <= 40; j++) LL40_P3[j] = LL40_P3[j - 1] * 3;
  for (int b = 0; b <= LL40_TB; b++)
    for (uint32_t r = 0; r < (1u << b); r++) { uint64_t t = r; for (int i = 0; i < b; i++) t += t >> 1; LL40_T[b][r] = (uint32_t)t; }
}

// H^k(r) for r < 2^k, k <= 40: rounds of LL40_TB steps then the remainder (k is a compile-time constant at the call sites)
static inline __attribute__((always_inline)) uint64_t ll40_leaf(uint64_t t, const int k) {
  int i = 0;
  for (; i + LL40_TB <= k; i += LL40_TB) t = (t >> LL40_TB) * ll40_pow3c(LL40_TB) + LL40_T[LL40_TB][t & (LL40_TN - 1)];
  const int b = k - i;
  if (b) t = (t >> b) * ll40_pow3c(b) + LL40_T[b][t & ((1u << b) - 1)];
  return t;
}

// one pass of k steps on x[0..n), in place, x has room for n+1 limbs; returns the normalized length
static inline __attribute__((always_inline)) size_t ll40_pass(ll40_limb *x, size_t n, const int k) {
  if (!n) return 0;
  const uint64_t C = ll40_pow3c(k);
  uint64_t h = ll40_leaf(x[0] & ((1ULL << k) - 1), k);
  if (n == 1) {
    ll40_u128 y = (ll40_u128)(x[0] >> k) * C + h;
    x[0] = (ll40_limb)y; x[1] = (ll40_limb)(y >> 64);
    return x[1] ? 2 : x[0] ? 1 : 0;
  }
  // z = s * C, s[i] = x >> k (n limbs, top limb x[n-1] >> k); then y = z + h
  uint64_t cur = x[0], cy = 0;
  size_t i;
  for (i = 0; i + 1 < n; i++) {
    uint64_t nx = x[i + 1];
    uint64_t s = (cur >> k) | (nx << (64 - k));
    ll40_u128 p = (ll40_u128)s * C + cy;
    x[i] = (uint64_t)p; cy = (uint64_t)(p >> 64); cur = nx;
  }
  {
    ll40_u128 p = (ll40_u128)(cur >> k) * C + cy;
    x[i] = (uint64_t)p; x[i + 1] = (uint64_t)(p >> 64);
  }
  // + h at limb 0; carry ripples (rarely past limb 1)
  unsigned long long y0;
  if (_addcarry_u64(0, x[0], h, &y0)) { x[0] = y0; size_t j = 1; while (++x[j] == 0) j++; }
  else x[0] = y0;
  return n + (x[n] != 0);           // H^k(x) >= x, so the length never drops below n
}

static size_t ll40_A(ll40_limb *out, const ll40_limb *in, size_t n, uint64_t K) {
  if (out != in) memcpy(out, in, n * sizeof(ll40_limb));
  uint64_t steps = 64 * K, p = steps / 40;
  for (uint64_t j = 0; j < p; j++) n = ll40_pass(out, n, 40);
  switch ((int)(steps % 40)) {      // 64K mod 40 is a multiple of 8
    case 0: break;
    case 8: n = ll40_pass(out, n, 8); break;
    case 16: n = ll40_pass(out, n, 16); break;
    case 24: n = ll40_pass(out, n, 24); break;
    case 32: n = ll40_pass(out, n, 32); break;
  }
  return n;
}
#endif
