// Residues of limb arrays modulo a 61-bit prime p, for cheap end-to-end checks: if C = A * B then
// res(C) = res(A) res(B) mod p, and a wrong product passes only if the error is a multiple of p.
// res(x[0..n)) = sum x[i] 2^(64 i) mod p, by Montgomery reduction from the low end (no divisions), 4 streams.
#ifndef RESID_H
#define RESID_H
#include <stdint.h>
#include <stddef.h>
typedef unsigned __int128 r128;
typedef struct { uint64_t p, R[5], pinv; } resid_t;     // R[i] = 2^(64 i) mod p, i <= 4; pinv = -p^-1 mod 2^64

static inline uint64_t r_mulmod(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((r128)a * b % p); }
static inline uint64_t r_addmod(uint64_t a, uint64_t b, uint64_t p) { uint64_t s = a + b; return s >= p ? s - p : s; }
static inline uint64_t r_powmod(uint64_t a, uint64_t e, uint64_t p) {
  uint64_t r = 1 % p; while (e) { if (e & 1) r = r_mulmod(r, a, p); a = r_mulmod(a, a, p); e >>= 1; } return r;
}
static inline void resid_init(resid_t *c, uint64_t p) {
  c->p = p; c->R[0] = 1 % p; uint64_t r64 = (uint64_t)(((r128)1 << 64) % p);
  for (int i = 1; i <= 4; i++) c->R[i] = r_mulmod(c->R[i - 1], r64, p);
  uint64_t inv = p;                                    // Newton: p^-1 mod 2^64 (p odd)
  for (int i = 0; i < 6; i++) inv *= 2 - p * inv;
  c->pinv = 0 - inv;
}
// residue of x[0..n) (as an integer). Montgomery from the low end: acc <- (acc + x_i) 2^-64 mod p gives
// S 2^(-64 n); four interleaved streams hide the multiply latency; one powmod puts the 2^(64 len) back.
static inline uint64_t r_redc(const resid_t *c, r128 T) {     // T < 2^64 p  ->  T 2^-64 mod p
  uint64_t m = (uint64_t)T * c->pinv;
  r128 t = (T + (r128)m * c->p) >> 64;
  return t >= c->p ? (uint64_t)(t - c->p) : (uint64_t)t;
}
static inline uint64_t resid_seg(const resid_t *c, const uint64_t *x, size_t n) {   // S 2^(-64 n)
  uint64_t a = 0; for (size_t i = 0; i < n; i++) a = r_redc(c, (r128)a + x[i]); return a;
}
static inline uint64_t resid(const resid_t *c, const uint64_t *x, size_t n) {
  uint64_t p = c->p;
  if (n < 64) { uint64_t a = resid_seg(c, x, n); return r_mulmod(a, r_powmod(c->R[1], n, p), p); }
  size_t q = n / 4, l3 = n - 3 * q;
  const uint64_t *x0 = x, *x1 = x + q, *x2 = x + 2 * q, *x3 = x + 3 * q;
  uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
  for (size_t i = 0; i < q; i++) {
    a0 = r_redc(c, (r128)a0 + x0[i]); a1 = r_redc(c, (r128)a1 + x1[i]);
    a2 = r_redc(c, (r128)a2 + x2[i]); a3 = r_redc(c, (r128)a3 + x3[i]);
  }
  for (size_t i = q; i < l3; i++) a3 = r_redc(c, (r128)a3 + x3[i]);
  // segment j holds S_j 2^(-64 len_j); its value in S is S_j 2^(64 off_j)
  uint64_t Rq = r_powmod(c->R[1], q, p), R3 = r_powmod(c->R[1], l3, p);
  uint64_t s0 = r_mulmod(a0, Rq, p), s1 = r_mulmod(a1, Rq, p), s2 = r_mulmod(a2, Rq, p), s3 = r_mulmod(a3, R3, p);
  uint64_t o1 = Rq, o2 = r_mulmod(Rq, Rq, p), o3 = r_mulmod(o2, Rq, p);
  uint64_t r = s0;
  r = r_addmod(r, r_mulmod(s1, o1, p), p); r = r_addmod(r, r_mulmod(s2, o2, p), p); r = r_addmod(r, r_mulmod(s3, o3, p), p);
  return r;
}
// value at limb offset w: res * 2^(64 w)
static inline uint64_t resid_shift(const resid_t *c, uint64_t r, uint64_t w) {
  return r_mulmod(r, r_powmod(c->R[1], w, c->p), c->p);
}
// a random 61-bit prime (Miller-Rabin with fixed bases, deterministic below 2^64)
static inline int r_isprime(uint64_t n) {
  if (n < 2) return 0;
  static const uint64_t B[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
  for (int i = 0; i < 12; i++) if (n % B[i] == 0) return n == B[i];
  uint64_t d = n - 1; int s = 0; while (!(d & 1)) { d >>= 1; s++; }
  for (int i = 0; i < 12; i++) {
    uint64_t x = r_powmod(B[i], d, n);
    if (x == 1 || x == n - 1) continue;
    int ok = 0; for (int k = 1; k < s; k++) { x = r_mulmod(x, x, n); if (x == n - 1) { ok = 1; break; } }
    if (!ok) return 0;
  }
  return 1;
}
static inline uint64_t r_random_prime(uint64_t seed) {
  uint64_t x = seed ^ 0x9e3779b97f4a7c15ull;
  for (;;) {
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    uint64_t c = (x >> 3) | (1ull << 60) | 1;       // in [2^60, 2^61)
    if (r_isprime(c)) return c;
  }
}
#endif
