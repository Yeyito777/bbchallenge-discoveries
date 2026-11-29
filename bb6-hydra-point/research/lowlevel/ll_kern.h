// LOWLEVEL kernels for the bottom of the Hydra recursion.
//   ll_h64(r)          = H^64(r) for one limb r (128-bit result), table rounds of LL_TB steps
//   ll_pass(x, n)      : x <- (x >> 64) * 3^64 + H^64(x mod 2^64), in place, returns new length (x has room for n+1)
//   ll_A(out, in, n, K): out = H^(64K)(in) by K limb passes (out may alias in; out needs room for n + K*0.585 + 2 limbs)
// Exact for every input: H^64(2^64 s + r) = 3^64 s + H^64(r).
#ifndef LL_KERN_H
#define LL_KERN_H
#include <stdint.h>
#include <string.h>
#include <stddef.h>
typedef unsigned __int128 ll_u128;
typedef uint64_t ll_limb;

#ifndef LL_TB
#define LL_TB 12
#endif
#define LL_TN (1u << LL_TB)
static uint32_t LL_T[LL_TN];       // LL_T[r] = H^LL_TB(r)
static uint64_t LL_C;              // 3^LL_TB
static const ll_limb LL_P0 = 0x7932278c797ebd01ULL, LL_P1 = 0x0000002b56d4af8fULL;   // 3^64 = P1*2^64 + P0 (checked at init)

static void ll_init(void) {
  LL_C = 1; for (int i = 0; i < LL_TB; i++) LL_C *= 3;
  for (uint32_t r = 0; r < LL_TN; r++) { uint64_t t = r; for (int i = 0; i < LL_TB; i++) t += t >> 1; LL_T[r] = (uint32_t)t; }
  ll_u128 p = 1; for (int i = 0; i < 64; i++) p *= 3;
  if ((ll_limb)p != LL_P0 || (ll_limb)(p >> 64) != LL_P1) __builtin_trap();
}

// H^64(r): 64/LL_TB full rounds, then one partial round of 64 mod LL_TB steps
static inline ll_u128 ll_h64(ll_limb r) {
  ll_u128 t = r;
  for (int i = 0; i < 64 / LL_TB; i++) t = (t >> LL_TB) * LL_C + LL_T[(uint32_t)t & (LL_TN - 1)];
#if 64 % LL_TB
  {
    enum { RB = 64 % LL_TB };
    uint64_t c = 1; for (int i = 0; i < RB; i++) c *= 3;
    // LL_T[r] for r < 2^RB is not H^RB(r); use the table of the low RB bits via H^RB(r) = H^RB computed directly
    uint32_t lo = (uint32_t)t & ((1u << RB) - 1);
    uint64_t h = lo; for (int i = 0; i < RB; i++) h += h >> 1;
    t = (t >> RB) * c + h;
  }
#endif
  return t;
}

static inline size_t ll_pass(ll_limb *x, size_t n) {
  if (!n) return 0;
  ll_u128 h = ll_h64(x[0]);
  if (n == 1) { x[0] = (ll_limb)h; x[1] = (ll_limb)(h >> 64); return x[1] ? 2 : (x[0] ? 1 : 0); }
  // y = s*P0 + (s*P1 << 64) + h, s = x[1..n)
  ll_limb cu = 0, vprev = (ll_limb)h, cv = (ll_limb)(h >> 64), c = 0;
  size_t i;
  for (i = 0; i + 1 < n; i++) {
    ll_limb s = x[i + 1];
    ll_u128 pu = (ll_u128)s * LL_P0 + cu; cu = (ll_limb)(pu >> 64);
    ll_u128 sum = (ll_u128)(ll_limb)pu + vprev + c; x[i] = (ll_limb)sum; c = (ll_limb)(sum >> 64);
    ll_u128 pv = (ll_u128)s * LL_P1 + cv; vprev = (ll_limb)pv; cv = (ll_limb)(pv >> 64);
  }
  // limb n-1: cu + vprev + c ; limb n: cv + carry
  ll_u128 sum = (ll_u128)cu + vprev + c; x[i] = (ll_limb)sum; x[i + 1] = cv + (ll_limb)(sum >> 64);
  n = n + 1;
  while (n && !x[n - 1]) n--;
  return n;
}

static inline size_t ll_A(ll_limb *out, const ll_limb *in, size_t n, uint64_t K) {
  if (out != in) memcpy(out, in, n * sizeof(ll_limb));
  for (uint64_t j = 0; j < K; j++) n = ll_pass(out, n);
  return n;
}
#endif
