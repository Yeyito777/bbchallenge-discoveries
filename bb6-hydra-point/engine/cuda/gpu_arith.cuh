/* cuda/gpu_arith.cuh: modular arithmetic for the three 64-bit NTT primes of gpu_ntt.cu.
 *
 * Every prime has the form p = 2^64 - k*2^32 + 1 with small k (verified prime, see PRIMES below), so
 *   - p^-1 mod 2^64 = 1 + k*2^32: the Montgomery quotient m = lo + ((lo*k mod 2^32) << 32) costs one 32-bit multiply;
 *   - hi(m*p) = m - A - [B*2^32 > m] where m*k = A*2^32 + B: two 32x32 products instead of a 64x64 high product;
 *   - 2^64 = p + eps with eps = k*2^32 - 1, so a carry out of a 64-bit add is folded by adding eps.
 * Montgomery radix R = 2^64. Data stays in the plain domain: constants (twiddles, scales) are stored times R, and
 * mmul(x, cR) = x*c. All values are kept fully reduced in [0, p).
 *
 * PRIMES (python-verified: strong probable-prime tests with 13 bases + 50 random Fermat bases each):
 *   p0 = 2^64 - 19456 *2^32 + 1 = 0xffffb40000000001, v2(p0-1) = 42, smallest non-residue 7
 *   p1 = 2^64 - 114688*2^32 + 1 = 0xfffe400000000001, v2(p1-1) = 46, smallest non-residue 7
 *   p2 = 2^64 - 147456*2^32 + 1 = 0xfffdc00000000001, v2(p2-1) = 46, smallest non-residue 3
 *   p0 p1 p2 > 2^191.9999: a convolution coefficient of an x bn limbs (< min(an,bn) 2^128) is exact for
 *   min(an,bn) < 2^63; transforms up to 2^42 points.
 * Root convention (shared with the engine's CPU reference): w_N = x^((p-1)/N), x the smallest non-residue. */
#ifndef GPU_ARITH_CUH
#define GPU_ARITH_CUH

#include <stdint.h>

#define GN_K0 19456u
#define GN_K1 114688u
#define GN_K2 147456u
#define GN_P(k) ((uint64_t)0 - ((uint64_t)(k) << 32) + 1)

namespace gn {

template <int PI> struct Pr;
template <> struct Pr<0> { static constexpr uint32_t k = GN_K0; static constexpr uint64_t p = GN_P(GN_K0); };
template <> struct Pr<1> { static constexpr uint32_t k = GN_K1; static constexpr uint64_t p = GN_P(GN_K1); };
template <> struct Pr<2> { static constexpr uint32_t k = GN_K2; static constexpr uint64_t p = GN_P(GN_K2); };

/* Montgomery product a*b*2^-64 mod p for a, b < p (any a*b < p*2^64 works) */
template <int PI> __device__ __forceinline__ uint64_t mmul(uint64_t a, uint64_t b) {
  constexpr uint32_t k = Pr<PI>::k;
  constexpr uint64_t p = Pr<PI>::p;
  uint64_t lo = a * b, hi = __umul64hi(a, b);
  uint64_t m = lo + ((uint64_t)((uint32_t)lo * k) << 32);
  uint64_t m0k = (uint64_t)(uint32_t)m * k;
  uint64_t A = (m >> 32) * k + (m0k >> 32);
  uint64_t mphi = m - A - ((m0k << 32) > m ? 1u : 0u);
  uint64_t r = hi - mphi;
  return hi < mphi ? r + p : r;
}
template <int PI> __device__ __forceinline__ uint64_t madd(uint64_t a, uint64_t b) {
  constexpr uint64_t p = Pr<PI>::p, eps = ((uint64_t)Pr<PI>::k << 32) - 1;
  uint64_t s = a + b;
  if (s < a) return s + eps;
  return s >= p ? s - p : s;
}
template <int PI> __device__ __forceinline__ uint64_t msub(uint64_t a, uint64_t b) {
  constexpr uint64_t p = Pr<PI>::p;
  uint64_t d = a - b;
  return a < b ? d + p : d;
}
/* any 64-bit word to [0, p) (p > 2^63, so one subtraction) */
template <int PI> __device__ __forceinline__ uint64_t mred(uint64_t a) {
  constexpr uint64_t p = Pr<PI>::p;
  return a >= p ? a - p : a;
}

} /* namespace gn */

#endif /* GPU_ARITH_CUH */
