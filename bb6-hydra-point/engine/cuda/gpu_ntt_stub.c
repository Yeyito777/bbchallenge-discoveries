/* cuda/gpu_ntt_stub.c: bit-exact CPU stand-in for the CUDA library behind cuda/gpu_ntt.h (make USE_CUDA_STUB=1).
 *
 * Two parts:
 *  1. gnref_*: an exact reference of the 3-prime 64-bit NTT layout (radix-2 DIF/DIT, truncated inverse column
 *     transform, 192-bit Garner CRT with carry propagation). ooc/ooc_pbp.c includes this file with
 *     GPU_NTT_REF_ONLY defined to get these as static CPU fallbacks and as the start-up self-test of a real library.
 *  2. The gpu_ntt.h ABI on the CPU: products by GMP (mpn_mul) or, below GPU_STUB_NTT output limbs, by the
 *     reference 3-prime NTT; the 4-step primitives by the reference; counters kept atomically.
 *
 * Transform layout (the contract a real library must match for OOC_GPU's CPU fallback and self-test):
 *  - primes from gpu_ntt_prime(); this stub: p0 = 2^64-2^32+1, p1 = 2^64-2^34+1, p2 = 2^64-2^40+1. A transform of
 *    N = 2^(l1+l2) points needs 2^(l1+l2) | p-1.
 *  - w_N = x^((p-1)/N) with x the smallest integer >= 2 such that x^((p-1)/2) = p-1 (a non-residue).
 *  - gpu_bailey_fwd(buf, l1, l2, Rx, Rout, pi): R = 2^l1 rows, C = 2^l2 columns, row-major; input buf[r*C+m] is the
 *    coefficient of y^(r*C+m) (in [0,p)) for r < Rx, rows >= Rx are taken as zero. Output buf[s*C+j], s < Rout:
 *    A(w_N^(brev_l1(s) + R*brev_l2(j))): column DIF (outputs bit-reversed, the first Rout kept), twist of row s,
 *    column m by w_N^(brev_l1(s)*m), row DIF (outputs bit-reversed). The first Rout rows of a transform made with a
 *    larger Rout are the transform with that Rout (prefix property).
 *  - gpu_bailey_mul_inv(a, bhat, l1, l2, Rout, pi): a *= bhat pointwise, then the exact inverse, scaled by 1/N:
 *    a[r*C+m] = coefficient r*C+m of the product for r < Rout (valid when the product has at most Rout*C
 *    coefficients: each column's polynomial then has degree < Rout and the truncated inverse recovers it).
 *  - gpu_crt3_carry(z, zn, r0, r1, r2, len): z[0..zn) = (sum_{i<len} c_i 2^(64 i)) mod 2^(64 zn), c_i in
 *    [0, p0 p1 p2) the CRT of (r0[i], r1[i], r2[i]); all zn limbs are written.
 *
 * Stub-only environment: GPU_STUB_NTT=LIMBS (products of at most LIMBS output limbs through the 3-prime NTT; 0 =
 * none, default), GPU_STUB_VRAM_GB (pretend VRAM, default 80), GPU_STUB_FAIL=1 (gpu_ntt_init fails),
 * GPU_STUB_FAIL_EVERY=k (every k-th product / transform / CRT call returns 0: tests the callers' fallbacks). */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <gmp.h>

typedef unsigned __int128 gn_u128;

static inline uint64_t gn_add(uint64_t a, uint64_t b, uint64_t p) { uint64_t s = a + b; return (s < a || s >= p) ? s - p : s; }
static inline uint64_t gn_sub(uint64_t a, uint64_t b, uint64_t p) { return a >= b ? a - b : a - b + p; }
static inline uint64_t gn_mul(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((gn_u128)a * b % p); }
static uint64_t gn_pow(uint64_t a, uint64_t e, uint64_t p) {
  uint64_t r = 1 % p; a %= p;
  while (e) { if (e & 1) r = gn_mul(r, a, p); a = gn_mul(a, a, p); e >>= 1; }
  return r;
}
static __attribute__((unused)) uint64_t gn_inv(uint64_t a, uint64_t p) { return gn_pow(a, p - 2, p); }
static inline size_t gn_brev(size_t x, unsigned b) { size_t r = 0; for (unsigned k = 0; k < b; k++) { r = (r << 1) | (x & 1); x >>= 1; } return r; }
static __attribute__((unused)) unsigned gn_clog2(size_t n) { unsigned l = 0; while (((size_t)1 << l) < n) l++; return l; }

/* a primitive 2^L-th root of unity mod p by the contract's rule; 0 if 2^L does not divide p-1 */
static __attribute__((unused)) uint64_t gnref_root(uint64_t p, unsigned L) {
  if (p < 3 || L > 63 || (unsigned)__builtin_ctzll(p - 1) < L) return 0;
  for (uint64_t x = 2; x < 1000; x++)
    if (gn_pow(x, (p - 1) / 2, p) == p - 1) return gn_pow(x, (p - 1) >> L, p);
  return 0;
}

/* pw[j] = w^j for j < M (w of order M) */
static uint64_t *gn_powtab(uint64_t w, size_t M, uint64_t p) {
  uint64_t *t = malloc(M * sizeof *t); if (!t) return 0;
  t[0] = 1; for (size_t j = 1; j < M; j++) t[j] = gn_mul(t[j - 1], w, p);
  return t;
}
/* DIF in place, natural in, bit-reversed out, size n; w_n = pw[st] (pw of order M = n*st) */
static void gn_dif(uint64_t *x, size_t n, const uint64_t *pw, size_t st, uint64_t p) {
  for (size_t len = n; len >= 2; len >>= 1) {
    size_t h = len >> 1, s = st * (n / len);
    for (size_t b = 0; b < n; b += len)
      for (size_t j = 0; j < h; j++) {
        uint64_t u = x[b + j], v = x[b + j + h];
        x[b + j] = gn_add(u, v, p); x[b + j + h] = gn_mul(gn_sub(u, v, p), pw[j * s], p);
      }
  }
}
/* inverse of gn_dif (bit-reversed in, natural out), scaled by 1/n */
static void gn_idif(uint64_t *x, size_t n, const uint64_t *pw, size_t st, uint64_t p) {
  size_t M = n * st;
  for (size_t len = 2; len <= n; len <<= 1) {
    size_t h = len >> 1, s = st * (n / len);
    for (size_t b = 0; b < n; b += len)
      for (size_t j = 0; j < h; j++) {
        uint64_t u = x[b + j], v = gn_mul(x[b + j + h], pw[(M - j * s) % M], p);
        x[b + j] = gn_add(u, v, p); x[b + j + h] = gn_sub(u, v, p);
      }
  }
  if (n > 1) { uint64_t ni = gn_inv(n % p, p); for (size_t i = 0; i < n; i++) x[i] = gn_mul(x[i], ni, p); }
}
/* truncated inverse: v[0..k) are the first k (bit-reversed) DIF outputs of f, size n (w_n = pw[st], M = n*st).
 * tail = 0: f has degree < k; f[0..n) is written (zeros from k). tail = 1: f[k..n) holds known coefficients on
 * entry; f[0..k) is written. Returns 0 on allocation failure. */
static int gn_itft(uint64_t *f, const uint64_t *v, size_t n, size_t k, const uint64_t *pw, size_t st, uint64_t p, int tail) {
  size_t M = n * st;
  if (k == 0) { if (!tail) memset(f, 0, n * sizeof *f); return 1; }
  if (k == n) { memcpy(f, v, n * sizeof *f); gn_idif(f, n, pw, st, p); return 1; }
  if (tail) {                                   /* take the known tail's outputs off, then solve with a zero tail */
    uint64_t *t = malloc(2 * n * sizeof *t); if (!t) return 0;
    uint64_t *g = t + n;
    memset(t, 0, k * sizeof *t); memcpy(t + k, f + k, (n - k) * sizeof *t);
    gn_dif(t, n, pw, st, p);
    for (size_t i = 0; i < k; i++) t[i] = gn_sub(v[i], t[i], p);
    int ok = gn_itft(g, t, n, k, pw, st, p, 0);
    if (ok) memcpy(f, g, k * sizeof *f);
    free(t); return ok;
  }
  size_t h = n >> 1;
  if (k <= h) {                                 /* f = f mod (y^h - 1): the first half's outputs are all there is */
    if (!gn_itft(f, v, h, k, pw, 2 * st, p, 0)) return 0;
    memset(f + h, 0, h * sizeof *f); return 1;
  }
  /* k > h: g0 = f_lo + f_hi from all h first-half outputs; g1(y) = (f_lo - f_hi)(w_n y) from the next m = k - h */
  size_t m = k - h;
  uint64_t *g0 = malloc(2 * h * sizeof *g0); if (!g0) return 0;
  uint64_t *g1 = g0 + h;
  memcpy(g0, v, h * sizeof *g0); gn_idif(g0, h, pw, 2 * st, p);
  for (size_t i = m; i < h; i++) g1[i] = gn_mul(g0[i], pw[i * st], p);     /* f_hi[i] = 0 for i >= m */
  if (!gn_itft(g1, v + h, h, m, pw, 2 * st, p, 1)) { free(g0); return 0; }
  uint64_t i2 = (p + 1) / 2;
  for (size_t i = 0; i < m; i++) {
    uint64_t d = gn_mul(g1[i], pw[(M - i * st) % M], p);                 /* f_lo - f_hi */
    f[i] = gn_mul(gn_add(g0[i], d, p), i2, p); f[h + i] = gn_mul(gn_sub(g0[i], d, p), i2, p);
  }
  for (size_t i = m; i < h; i++) { f[i] = g0[i]; f[h + i] = 0; }
  free(g0); return 1;
}

/* the 4-step forward transform of the contract (see the top); returns 0 if the prime does not allow 2^(l1+l2) */
static __attribute__((unused)) int gnref_fwd(uint64_t *buf, size_t l1, size_t l2, size_t Rx, size_t Rout, uint64_t p) {
  size_t R = (size_t)1 << l1, C = (size_t)1 << l2, N = R * C;
  if (Rout > R || Rx > R) return 0;
  uint64_t w = gnref_root(p, (unsigned)(l1 + l2)); if (!w) return 0;
  uint64_t *pR = gn_powtab(gn_pow(w, C, p), R, p), *pC = gn_powtab(gn_pow(w, R, p), C, p);
  int ok = pR && pC;
  if (ok) {
    #pragma omp parallel for schedule(dynamic, 64)
    for (size_t m = 0; m < C; m++) {
      uint64_t *col = malloc(R * sizeof *col);
      if (!col) { ok = 0; continue; }
      for (size_t r = 0; r < R; r++) col[r] = r < Rx ? buf[r * C + m] % p : 0;
      gn_dif(col, R, pR, 1, p);
      for (size_t s = 0; s < Rout; s++) buf[s * C + m] = col[s];
      free(col);
    }
  }
  if (ok) {
    #pragma omp parallel for schedule(dynamic, 1)
    for (size_t s = 0; s < Rout; s++) {
      uint64_t *row = buf + s * C, z = gn_pow(w, (gn_brev(s, (unsigned)l1) % N), p), t = 1;
      for (size_t m = 0; m < C; m++) { row[m] = gn_mul(row[m], t, p); t = gn_mul(t, z, p); }
      gn_dif(row, C, pC, 1, p);
    }
  }
  free(pR); free(pC);
  return ok;
}

/* pointwise a *= b, then the inverse of the contract (see the top); returns 0 if unsupported */
static __attribute__((unused)) int gnref_mul_inv(uint64_t *a, const uint64_t *b, size_t l1, size_t l2, size_t Rout, uint64_t p) {
  size_t R = (size_t)1 << l1, C = (size_t)1 << l2, N = R * C;
  if (Rout > R || !Rout) return Rout == 0;
  uint64_t w = gnref_root(p, (unsigned)(l1 + l2)); if (!w) return 0;
  uint64_t winv = gn_inv(w, p);
  uint64_t *pR = gn_powtab(gn_pow(w, C, p), R, p), *pC = gn_powtab(gn_pow(w, R, p), C, p);
  int ok = pR && pC;
  if (ok) {
    #pragma omp parallel for schedule(dynamic, 1)
    for (size_t s = 0; s < Rout; s++) {
      uint64_t *row = a + s * C; const uint64_t *br = b + s * C;
      for (size_t j = 0; j < C; j++) row[j] = gn_mul(row[j] % p, br[j] % p, p);
      gn_idif(row, C, pC, 1, p);
      uint64_t z = gn_pow(winv, gn_brev(s, (unsigned)l1) % N, p), t = 1;
      for (size_t m = 0; m < C; m++) { row[m] = gn_mul(row[m], t, p); t = gn_mul(t, z, p); }
    }
  }
  if (ok) {
    #pragma omp parallel for schedule(dynamic, 64)
    for (size_t m = 0; m < C; m++) {
      uint64_t *v = malloc(2 * R * sizeof *v);
      if (!v) { ok = 0; continue; }
      uint64_t *f = v + R;
      for (size_t s = 0; s < Rout; s++) v[s] = a[s * C + m];
      if (!gn_itft(f, v, R, Rout, pR, 1, p, 0)) ok = 0;
      else for (size_t r = 0; r < Rout; r++) a[r * C + m] = f[r];
      free(v);
    }
  }
  free(pR); free(pC);
  return ok;
}

/* z[0..zn) = (sum c_i 2^(64 i)) mod 2^(64 zn), c_i = CRT(r0[i], r1[i], r2[i]) in [0, p0 p1 p2) */
static __attribute__((unused)) int gnref_crt3_carry(uint64_t *z, size_t zn, const uint64_t *r0, const uint64_t *r1, const uint64_t *r2,
                                                    size_t len, const uint64_t P[3]) {
  uint64_t p0 = P[0], p1 = P[1], p2 = P[2];
  uint64_t i01 = gn_inv(p0 % p1, p1);
  gn_u128 p01 = (gn_u128)p0 * p1;
  uint64_t i012 = gn_inv((uint64_t)(p01 % p2), p2);
  mp_limb_t q[2] = {(mp_limb_t)p01, (mp_limb_t)(p01 >> 64)}, acc[5] = {0};   /* acc: running carry window */
  size_t n = len < zn ? len : zn;
  for (size_t i = 0; i < n; i++) {
    uint64_t x0 = r0[i] % p0, x1 = r1[i] % p1, x2 = r2[i] % p2;
    uint64_t t1 = gn_mul(gn_sub(x1, x0 % p1, p1), i01, p1);
    gn_u128 v = (gn_u128)p0 * t1 + x0;                    /* < p0 p1 */
    uint64_t t2 = gn_mul(gn_sub(x2, (uint64_t)(v % p2), p2), i012, p2);
    mp_limb_t c[4]; c[2] = mpn_mul_1(c, q, 2, t2); c[3] = 0;   /* p0 p1 t2, 3 limbs */
    mp_limb_t vv[2] = {(mp_limb_t)v, (mp_limb_t)(v >> 64)};
    mpn_add(c, c, 4, vv, 2);                              /* c_i < p0 p1 p2 < 2^192 */
    mpn_add(acc, acc, 5, c, 4);
    z[i] = acc[0]; acc[0] = acc[1]; acc[1] = acc[2]; acc[2] = acc[3]; acc[3] = acc[4]; acc[4] = 0;
  }
  for (size_t i = n; i < zn; i++) { z[i] = acc[0]; acc[0] = acc[1]; acc[1] = acc[2]; acc[2] = acc[3]; acc[3] = 0; }
  return 1;
}

/* z[0..an+bn) = a * b through the 3-prime 4-step transform (fwd, mul_inv, crt3); 0 if a prime or the CRT bound
 * does not allow the shape. Exercises the same code a disk product uses. */
static __attribute__((unused)) int gnref_mul(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn, const uint64_t P[3]) {
  if (!an || !bn) { memset(z, 0, (an + bn) * sizeof *z); return 1; }
  size_t zlen = an + bn - 1, mn = an < bn ? an : bn;
  /* c_i < mn (2^64-1)^2 must stay below p0 p1 p2 (> 2^191.99): mn < 2^63 is ample */
  if (mn >= ((size_t)1 << 62)) return 0;
  unsigned L = gn_clog2(zlen); if (L < 2) L = 2;
  size_t l2 = (L + 1) / 2, l1 = L - l2, C = (size_t)1 << l2, R = (size_t)1 << l1;
  size_t Rout = (zlen + C - 1) / C; if (Rout > R) Rout = R;
  size_t nb = Rout * C;
  uint64_t *x = malloc(nb * sizeof *x), *y = malloc(nb * sizeof *y), *res[3] = {0, 0, 0};
  int ok = x && y;
  for (int pi = 0; ok && pi < 3; pi++) {
    memset(x, 0, nb * sizeof *x); memset(y, 0, nb * sizeof *y);
    for (size_t i = 0; i < an; i++) x[i] = a[i] % P[pi];
    for (size_t i = 0; i < bn; i++) y[i] = b[i] % P[pi];
    ok = gnref_fwd(x, l1, l2, (an + C - 1) / C, Rout, P[pi]) && gnref_fwd(y, l1, l2, (bn + C - 1) / C, Rout, P[pi])
      && gnref_mul_inv(x, y, l1, l2, Rout, P[pi]);
    if (ok) { res[pi] = malloc(zlen * sizeof *x); ok = res[pi] != 0; if (ok) memcpy(res[pi], x, zlen * sizeof *x); }
  }
  if (ok) ok = gnref_crt3_carry(z, an + bn, res[0], res[1], res[2], zlen, P);
  free(x); free(y); for (int pi = 0; pi < 3; pi++) free(res[pi]);
  return ok;
}

#ifndef GPU_NTT_REF_ONLY
/* ---------------------------------------------------------------- the gpu_ntt.h ABI, on the CPU */
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include "gpu_ntt.h"

static const uint64_t GN_P[3] = {0xFFFFFFFF00000001ull, 0xFFFFFFFC00000001ull, 0xFFFFFF0000000001ull};
static _Atomic int GN_INIT;
static _Atomic unsigned long GN_NMUL, GN_NPRE, GN_CALLS;
static _Atomic uint64_t GN_T_TOTAL, GN_T_KERN, GN_T_H2D, GN_T_D2H;   /* nanoseconds */
static _Atomic size_t GN_VRAM_USED;
static size_t GN_VRAM_TOTAL, GN_NTTMAX; static long GN_FAIL_EVERY;

struct gpu_precomp_s { uint64_t *b; size_t bn, an_max, bytes; int in_vram; };

static uint64_t gn_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void gn_time(uint64_t t0) { uint64_t d = gn_ns() - t0; atomic_fetch_add(&GN_T_TOTAL, d); atomic_fetch_add(&GN_T_KERN, d); }
static int gn_fail(void) {            /* GPU_STUB_FAIL_EVERY=k: every k-th call reports "unsupported" */
  unsigned long c = atomic_fetch_add(&GN_CALLS, 1) + 1;
  return GN_FAIL_EVERY > 0 && c % (unsigned long)GN_FAIL_EVERY == 0;
}
static void gn_env(void) {
  const char *e;
  double gb = (e = getenv("GPU_STUB_VRAM_GB")) ? atof(e) : 80.0;
  GN_VRAM_TOTAL = (size_t)(gb * 1073741824.0);
  GN_NTTMAX = (e = getenv("GPU_STUB_NTT")) ? strtoull(e, 0, 10) : 0;
  GN_FAIL_EVERY = (e = getenv("GPU_STUB_FAIL_EVERY")) ? atol(e) : 0;
}
static pthread_once_t GN_ONCE = PTHREAD_ONCE_INIT;

int gpu_ntt_init(int device_id) {
  (void)device_id;
  pthread_once(&GN_ONCE, gn_env);
  const char *e = getenv("GPU_STUB_FAIL");
  if (e && atoi(e)) return -1;
  atomic_store(&GN_INIT, 1);
  return 0;
}
void gpu_ntt_shutdown(void) { atomic_store(&GN_INIT, 0); }
size_t gpu_ntt_vram_total(void) { return atomic_load(&GN_INIT) ? GN_VRAM_TOTAL : 0; }
size_t gpu_ntt_vram_free(void) {
  if (!atomic_load(&GN_INIT)) return 0;
  size_t u = atomic_load(&GN_VRAM_USED); return u < GN_VRAM_TOTAL ? GN_VRAM_TOTAL - u : 0;
}
void gpu_ntt_stats(unsigned long *nmul, unsigned long *npre, double *t_total_s, double *t_h2d_s, double *t_kern_s, double *t_d2h_s) {
  if (nmul) *nmul = atomic_load(&GN_NMUL);
  if (npre) *npre = atomic_load(&GN_NPRE);
  if (t_total_s) *t_total_s = atomic_load(&GN_T_TOTAL) * 1e-9;
  if (t_h2d_s) *t_h2d_s = atomic_load(&GN_T_H2D) * 1e-9;
  if (t_kern_s) *t_kern_s = atomic_load(&GN_T_KERN) * 1e-9;
  if (t_d2h_s) *t_d2h_s = atomic_load(&GN_T_D2H) * 1e-9;
}
void gpu_ntt_reset_stats(void) {
  atomic_store(&GN_NMUL, 0); atomic_store(&GN_NPRE, 0);
  atomic_store(&GN_T_TOTAL, 0); atomic_store(&GN_T_KERN, 0); atomic_store(&GN_T_H2D, 0); atomic_store(&GN_T_D2H, 0);
}
int gpu_ntt_prime_count(void) { return 3; }
uint64_t gpu_ntt_prime(int pi) { return pi >= 0 && pi < 3 ? GN_P[pi] : 0; }

/* z = a * b (an + bn limbs) on the CPU: the reference NTT for small products when GPU_STUB_NTT asks, else GMP */
static int gn_product(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  if (!an || !bn) { memset(z, 0, (an + bn) * sizeof *z); return 1; }
  if (an + bn <= GN_NTTMAX && gnref_mul(z, a, an, b, bn, GN_P)) return 1;
  if (an >= bn) mpn_mul((mp_ptr)z, (mp_srcptr)a, (mp_size_t)an, (mp_srcptr)b, (mp_size_t)bn);
  else mpn_mul((mp_ptr)z, (mp_srcptr)b, (mp_size_t)bn, (mp_srcptr)a, (mp_size_t)an);
  return 1;
}
int gpu_ntt_mul(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  if (!atomic_load(&GN_INIT) || gn_fail()) return 0;
  uint64_t t0 = gn_ns(); int ok = gn_product(z, a, an, b, bn); gn_time(t0);
  if (ok) atomic_fetch_add(&GN_NMUL, 1);
  return ok;
}
gpu_precomp_t *gpu_precomp_init(const uint64_t *b, size_t bn, size_t an_max, int keep_on_gpu) {
  if (!atomic_load(&GN_INIT) || !bn || gn_fail()) return NULL;
  uint64_t t0 = gn_ns();
  gpu_precomp_t *P = calloc(1, sizeof *P);
  if (!P || !(P->b = malloc(bn * sizeof *P->b))) { free(P); return NULL; }
  memcpy(P->b, b, bn * sizeof *P->b);
  P->bn = bn; P->an_max = an_max;
  P->bytes = (size_t)3 * 8 * ((size_t)1 << gn_clog2(an_max + bn));   /* what 3-prime transforms of this size hold */
  if (keep_on_gpu) {                      /* claim pretend VRAM, if there is room */
    size_t u = atomic_load(&GN_VRAM_USED);
    while (u + P->bytes <= GN_VRAM_TOTAL && !atomic_compare_exchange_weak(&GN_VRAM_USED, &u, u + P->bytes)) ;
    P->in_vram = u + P->bytes <= GN_VRAM_TOTAL;
  }
  gn_time(t0); atomic_fetch_add(&GN_NPRE, 1);
  return P;
}
void gpu_precomp_free(gpu_precomp_t *P) {
  if (!P) return;
  if (P->in_vram) atomic_fetch_sub(&GN_VRAM_USED, P->bytes);
  free(P->b); free(P);
}
size_t gpu_precomp_bytes(const gpu_precomp_t *P) { return P ? P->bytes : 0; }
int gpu_precomp_in_vram(const gpu_precomp_t *P) { return P ? P->in_vram : 0; }
size_t gpu_precomp_bn(const gpu_precomp_t *P) { return P ? P->bn : 0; }
int gpu_mul_precomp(uint64_t *z, const uint64_t *a, size_t an, const gpu_precomp_t *P) {
  if (!P || an > P->an_max || !atomic_load(&GN_INIT) || gn_fail()) return 0;
  uint64_t t0 = gn_ns(); int ok = gn_product(z, a, an, P->b, P->bn); gn_time(t0);
  if (ok) atomic_fetch_add(&GN_NMUL, 1);
  return ok;
}
int gpu_mul_precomp_sum(uint64_t *z, size_t *zn_out, const uint64_t *const *sp, const size_t *sl, int ns, const gpu_precomp_t *P) {
  if (!P || ns < 1 || !atomic_load(&GN_INIT) || gn_fail()) return 0;
  size_t L = 0; for (int i = 0; i < ns; i++) if (sl[i] > L) L = sl[i];
  uint64_t t0 = gn_ns();
  uint64_t *s = calloc(L + 2, sizeof *s); if (!s) return 0;
  size_t n = 0;
  for (int i = 0; i < ns; i++) {
    size_t m = sl[i]; while (m && !sp[i][m - 1]) m--;
    if (!m) continue;
    if (m > n) { mp_limb_t c = n ? mpn_add((mp_ptr)s, (mp_srcptr)sp[i], (mp_size_t)m, (mp_srcptr)s, (mp_size_t)n) : (memcpy(s, sp[i], m * 8), 0); n = m; s[n] = c; n += c != 0; }
    else { mp_limb_t c = mpn_add((mp_ptr)s, (mp_srcptr)s, (mp_size_t)n, (mp_srcptr)sp[i], (mp_size_t)m); s[n] = c; n += c != 0; }
  }
  int ok = n <= P->an_max && gn_product(z, s, n, P->b, P->bn);
  if (ok) { size_t zn = n ? n + P->bn : 0; while (zn && !z[zn - 1]) zn--; *zn_out = zn; }   /* normalized (0: the sum is 0), as libgpuntt.a */
  free(s); gn_time(t0);
  if (ok) atomic_fetch_add(&GN_NMUL, 1);
  return ok;
}
int gpu_bailey_fwd(uint64_t *h_buf, size_t l1, size_t l2, size_t Rx, size_t Rout, int pi) {
  if (pi < 0 || pi > 2 || !atomic_load(&GN_INIT) || gn_fail()) return 0;
  uint64_t t0 = gn_ns(); int ok = gnref_fwd(h_buf, l1, l2, Rx, Rout, GN_P[pi]); gn_time(t0);
  if (ok) atomic_fetch_add(&GN_NPRE, 1);
  return ok;
}
int gpu_bailey_mul_inv(uint64_t *h_a, const uint64_t *h_bhat, size_t l1, size_t l2, size_t Rout, int pi) {
  if (pi < 0 || pi > 2 || !atomic_load(&GN_INIT) || gn_fail()) return 0;
  uint64_t t0 = gn_ns(); int ok = gnref_mul_inv(h_a, h_bhat, l1, l2, Rout, GN_P[pi]); gn_time(t0);
  if (ok) atomic_fetch_add(&GN_NMUL, 1);
  return ok;
}
int gpu_crt3_carry(uint64_t *h_z, size_t zn, const uint64_t *r0, const uint64_t *r1, const uint64_t *r2, size_t len) {
  if (!atomic_load(&GN_INIT) || gn_fail()) return 0;
  uint64_t t0 = gn_ns(); int ok = gnref_crt3_carry(h_z, zn, r0, r1, r2, len, GN_P); gn_time(t0);
  return ok;
}
void *gpu_pinned_alloc(size_t bytes) { return aligned_alloc(4096, (bytes + 4095) & ~(size_t)4095); }
void gpu_pinned_free(void *p) { free(p); }
#endif /* GPU_NTT_REF_ONLY */
