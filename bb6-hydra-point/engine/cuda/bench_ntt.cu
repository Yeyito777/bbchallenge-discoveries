/* cuda/bench_ntt.cu: bit-exact tests of libgpuntt against GMP and the engine's CPU layout reference, and benchmarks.
 *
 *   bench_ntt test [maxK]        all tests (products up to maxK limbs per operand; default 4194304)
 *   bench_ntt bench [ratio=r] [K ...]   timings of gpu_ntt_mul / gpu_mul_precomp at an = K, bn = K/r (default r = 1,
 *                                K = 4^7..4^13); build with FLINT=prefix for the FLINT columns
 *   bench_ntt one an bn [pat]    one gpu_ntt_mul vs GMP (pat: 0 random 1 all-ones 2 alternating 3 zeros 4 sparse 5 top)
 *   bench_ntt bailey             Bailey + CRT tests only
 *   bench_ntt bshape l1 l2 Rx Rout / bprod an bn   one Bailey shape / one product through the Bailey primitives
 * GPU_NTT_BUDGET_MB=m caps the library's device budget (forces the chunked out-of-VRAM paths). */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <chrono>
#include <thread>
#include <gmp.h>
#include "gpu_ntt.h"

/* ------------------------------------------------------------------ CPU layout reference
 * A copy of the gnref_* contract reference (engine-gpu-bridge/cuda/gpu_ntt_stub.c) so the Bailey/CRT outputs are
 * checked against the exact layout the engine's OOC_GPU path self-tests. */
typedef unsigned __int128 gn_u128;
static inline uint64_t gn_add(uint64_t a, uint64_t b, uint64_t p) { uint64_t s = a + b; return (s < a || s >= p) ? s - p : s; }
static inline uint64_t gn_sub(uint64_t a, uint64_t b, uint64_t p) { return a >= b ? a - b : a - b + p; }
static inline uint64_t gn_mul(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((gn_u128)a * b % p); }
static uint64_t gn_pow(uint64_t a, uint64_t e, uint64_t p) {
  uint64_t r = 1 % p; a %= p;
  while (e) { if (e & 1) r = gn_mul(r, a, p); a = gn_mul(a, a, p); e >>= 1; }
  return r;
}
static uint64_t gn_inv(uint64_t a, uint64_t p) { return gn_pow(a, p - 2, p); }
static inline size_t gn_brev(size_t x, unsigned b) { size_t r = 0; for (unsigned k = 0; k < b; k++) { r = (r << 1) | (x & 1); x >>= 1; } return r; }
static uint64_t gnref_root(uint64_t p, unsigned L) {
  if (p < 3 || L > 63 || (unsigned)__builtin_ctzll(p - 1) < L) return 0;
  for (uint64_t x = 2; x < 1000; x++)
    if (gn_pow(x, (p - 1) / 2, p) == p - 1) return gn_pow(x, (p - 1) >> L, p);
  return 0;
}
static uint64_t *gn_powtab(uint64_t w, size_t M, uint64_t p) {
  uint64_t *t = (uint64_t *)malloc(M * sizeof *t); if (!t) return 0;
  t[0] = 1; for (size_t j = 1; j < M; j++) t[j] = gn_mul(t[j - 1], w, p);
  return t;
}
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
static int gn_itft(uint64_t *f, const uint64_t *v, size_t n, size_t k, const uint64_t *pw, size_t st, uint64_t p, int tail) {
  size_t M = n * st;
  if (k == 0) { if (!tail) memset(f, 0, n * sizeof *f); return 1; }
  if (k == n) { memcpy(f, v, n * sizeof *f); gn_idif(f, n, pw, st, p); return 1; }
  if (tail) {
    uint64_t *t = (uint64_t *)malloc(2 * n * sizeof *t); if (!t) return 0;
    uint64_t *g = t + n;
    memset(t, 0, k * sizeof *t); memcpy(t + k, f + k, (n - k) * sizeof *t);
    gn_dif(t, n, pw, st, p);
    for (size_t i = 0; i < k; i++) t[i] = gn_sub(v[i], t[i], p);
    int ok = gn_itft(g, t, n, k, pw, st, p, 0);
    if (ok) memcpy(f, g, k * sizeof *f);
    free(t); return ok;
  }
  size_t h = n >> 1;
  if (k <= h) {
    if (!gn_itft(f, v, h, k, pw, 2 * st, p, 0)) return 0;
    memset(f + h, 0, h * sizeof *f); return 1;
  }
  size_t m = k - h;
  uint64_t *g0 = (uint64_t *)malloc(2 * h * sizeof *g0); if (!g0) return 0;
  uint64_t *g1 = g0 + h;
  memcpy(g0, v, h * sizeof *g0); gn_idif(g0, h, pw, 2 * st, p);
  for (size_t i = m; i < h; i++) g1[i] = gn_mul(g0[i], pw[i * st], p);
  if (!gn_itft(g1, v + h, h, m, pw, 2 * st, p, 1)) { free(g0); return 0; }
  uint64_t i2 = (p + 1) / 2;
  for (size_t i = 0; i < m; i++) {
    uint64_t d = gn_mul(g1[i], pw[(M - i * st) % M], p);
    f[i] = gn_mul(gn_add(g0[i], d, p), i2, p); f[h + i] = gn_mul(gn_sub(g0[i], d, p), i2, p);
  }
  for (size_t i = m; i < h; i++) { f[i] = g0[i]; f[h + i] = 0; }
  free(g0); return 1;
}
static int gnref_fwd(uint64_t *buf, size_t l1, size_t l2, size_t Rx, size_t Rout, uint64_t p) {
  size_t R = (size_t)1 << l1, C = (size_t)1 << l2, N = R * C;
  if (Rout > R || Rx > R) return 0;
  uint64_t w = gnref_root(p, (unsigned)(l1 + l2)); if (!w) return 0;
  uint64_t *pR = gn_powtab(gn_pow(w, C, p), R, p), *pC = gn_powtab(gn_pow(w, R, p), C, p);
  int ok = pR && pC;
  if (ok) {
#pragma omp parallel for schedule(dynamic, 64)
    for (size_t m = 0; m < C; m++) {
      uint64_t *col = (uint64_t *)malloc(R * sizeof *col);
      for (size_t r = 0; r < R; r++) col[r] = r < Rx ? buf[r * C + m] % p : 0;
      gn_dif(col, R, pR, 1, p);
      for (size_t s = 0; s < Rout; s++) buf[s * C + m] = col[s];
      free(col);
    }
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
static int gnref_mul_inv(uint64_t *a, const uint64_t *b, size_t l1, size_t l2, size_t Rout, uint64_t p) {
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
#pragma omp parallel for schedule(dynamic, 64)
    for (size_t m = 0; m < C; m++) {
      uint64_t *v = (uint64_t *)malloc(2 * R * sizeof *v);
      uint64_t *f = v + R;
      for (size_t s = 0; s < Rout; s++) v[s] = a[s * C + m];
      gn_itft(f, v, R, Rout, pR, 1, p, 0);
      for (size_t r = 0; r < Rout; r++) a[r * C + m] = f[r];
      free(v);
    }
  }
  free(pR); free(pC);
  return ok;
}
static int gnref_crt3_carry(uint64_t *z, size_t zn, const uint64_t *r0, const uint64_t *r1, const uint64_t *r2,
                            size_t len, const uint64_t P[3]) {
  uint64_t p0 = P[0], p1 = P[1], p2 = P[2];
  uint64_t i01 = gn_inv(p0 % p1, p1);
  gn_u128 p01 = (gn_u128)p0 * p1;
  uint64_t i012 = gn_inv((uint64_t)(p01 % p2), p2);
  mp_limb_t q[2] = {(mp_limb_t)p01, (mp_limb_t)(p01 >> 64)}, acc[5] = {0, 0, 0, 0, 0};
  size_t n = len < zn ? len : zn;
  for (size_t i = 0; i < n; i++) {
    uint64_t x0 = r0[i] % p0, x1 = r1[i] % p1, x2 = r2[i] % p2;
    uint64_t t1 = gn_mul(gn_sub(x1, x0 % p1, p1), i01, p1);
    gn_u128 v = (gn_u128)p0 * t1 + x0;
    uint64_t t2 = gn_mul(gn_sub(x2, (uint64_t)(v % p2), p2), i012, p2);
    mp_limb_t c[4]; c[2] = mpn_mul_1(c, q, 2, t2); c[3] = 0;
    mp_limb_t vv[2] = {(mp_limb_t)v, (mp_limb_t)(v >> 64)};
    mpn_add(c, c, 4, vv, 2);
    mpn_add(acc, acc, 5, c, 4);
    z[i] = acc[0]; acc[0] = acc[1]; acc[1] = acc[2]; acc[2] = acc[3]; acc[3] = acc[4]; acc[4] = 0;
  }
  for (size_t i = n; i < zn; i++) { z[i] = acc[0]; acc[0] = acc[1]; acc[1] = acc[2]; acc[2] = acc[3]; acc[3] = 0; }
  return 1;
}

/* ------------------------------------------------------------------ helpers */
static uint64_t rng_s = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return rng_s; }
static double now(void) { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
enum Pat { P_RAND, P_ONES, P_ALT, P_ZERO, P_SPARSE, P_TOP, NPAT };
static const char *PATN[NPAT] = {"random", "all-ones", "alternating", "zeros", "sparse", "top-heavy"};
static void fill(uint64_t *x, size_t n, int pat) {
  for (size_t i = 0; i < n; i++) {
    switch (pat) {
      case P_RAND: x[i] = rnd(); break;
      case P_ONES: x[i] = ~0ull; break;
      case P_ALT: x[i] = (i & 1) ? 0x5555555555555555ull : 0xAAAAAAAAAAAAAAAAull; break;
      case P_ZERO: x[i] = 0; break;
      case P_SPARSE: x[i] = (rnd() % 64 == 0) ? rnd() : 0; break;
      default: x[i] = (i + 2 >= n) ? ~0ull : rnd() >> 60; break;
    }
  }
}
static void gmp_mul(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  if (an >= bn) mpn_mul((mp_ptr)z, (mp_srcptr)a, (mp_size_t)an, (mp_srcptr)b, (mp_size_t)bn);
  else mpn_mul((mp_ptr)z, (mp_srcptr)b, (mp_size_t)bn, (mp_srcptr)a, (mp_size_t)an);
}
static long g_fail = 0, g_pass = 0;
static void report(const char *what, bool ok) {
  if (ok) g_pass++; else { g_fail++; printf("  FAIL %s\n", what); fflush(stdout); }
}
static bool eq(const uint64_t *x, const uint64_t *y, size_t n, size_t *where) {
  for (size_t i = 0; i < n; i++) if (x[i] != y[i]) { if (where) *where = i; return false; }
  return true;
}

/* x mod q for q = 2^61 - 1 and q = 2^64 - 59 (both prime), by Horner from the top limb */
static void mods(const uint64_t *x, size_t n, uint64_t &m61, uint64_t &m64) {
  const uint64_t M = (1ull << 61) - 1, Q = 0xFFFFFFFFFFFFFFC5ull;
  uint64_t r = 0, s = 0;
  for (size_t i = n; i-- > 0;) {
    gn_u128 t = ((gn_u128)r << 64) + (x[i] & M) + (gn_u128)(x[i] >> 61) * ((1ull << 61) % M);
    t = (t & M) + (t >> 61); t = (t & M) + (t >> 61);
    r = (uint64_t)t; if (r >= M) r -= M;
    s = (uint64_t)((((gn_u128)s << 64) + x[i]) % Q);
  }
  m61 = r; m64 = s;
}
/* z == a b checked mod two primes: for products too large for an in-RAM GMP reference */
static bool modcheck(const uint64_t *z, size_t zn, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  uint64_t za, zb, aa, ab, ba, bb;
  mods(z, zn, za, zb); mods(a, an, aa, ab); mods(b, bn, ba, bb);
  const uint64_t M = (1ull << 61) - 1, Q = 0xFFFFFFFFFFFFFFC5ull;
  return za == (uint64_t)((gn_u128)aa * ba % M) && zb == (uint64_t)((gn_u128)ab * bb % Q) &&
         z[0] == a[0] * b[0];
}

/* ------------------------------------------------------------------ product tests */
static void test_mul(size_t an, size_t bn, int pa, int pb, bool square) {
  const bool big = an + bn > ((size_t)1 << 25);          /* GMP reference needs too much host RAM */
  std::vector<uint64_t> a(an), b(bn), z(an + bn, 0xDEADBEEFull), r(big ? 0 : an + bn);
  fill(a.data(), an, pa);
  if (square) { bn = an; b = a; } else fill(b.data(), bn, pb);
  if (!big) gmp_mul(r.data(), a.data(), an, b.data(), bn);
  const uint64_t *bp = square ? a.data() : b.data();
  int ok = gpu_ntt_mul(z.data(), a.data(), an, bp, bn);
  size_t w = 0;
  bool good = ok && (big ? modcheck(z.data(), an + bn, a.data(), an, b.data(), bn) : eq(z.data(), r.data(), an + bn, &w));
  if (big && good) {                                     /* the check itself must see a one-bit error */
    z[(an + bn) / 3] ^= 1ull << 17;
    good = !modcheck(z.data(), an + bn, a.data(), an, b.data(), bn);
  }
  char buf[160];
  snprintf(buf, sizeof buf, "gpu_ntt_mul %zux%zu %s*%s%s (ret %d, first diff %zu)", an, bn, PATN[pa], PATN[pb],
           square ? " square" : "", ok, w);
  report(buf, good);
}
static void test_precomp(size_t an_max, size_t bn, int keep) {
  std::vector<uint64_t> b(bn);
  fill(b.data(), bn, P_RAND);
  gpu_precomp_t *P = gpu_precomp_init(b.data(), bn, an_max, keep);
  char buf[200];
  snprintf(buf, sizeof buf, "gpu_precomp_init an_max=%zu bn=%zu keep=%d", an_max, bn, keep);
  report(buf, P != nullptr);
  if (!P) return;
  report("gpu_precomp_bn", gpu_precomp_bn(P) == bn);
  const size_t ans[4] = {an_max, an_max / 2 + 1, 1, an_max > 7 ? an_max - 7 : 1};
  for (int t = 0; t < 4; t++) {
    size_t an = ans[t];
    for (int pat = 0; pat < 2; pat++) {
      std::vector<uint64_t> a(an), z(an + bn), r(an + bn);
      fill(a.data(), an, pat ? P_ONES : P_RAND);
      gmp_mul(r.data(), a.data(), an, b.data(), bn);
      int ok = gpu_mul_precomp(z.data(), a.data(), an, P);
      size_t w = 0;
      bool good = ok && eq(z.data(), r.data(), an + bn, &w);
      snprintf(buf, sizeof buf, "gpu_mul_precomp an=%zu bn=%zu %s vram=%d (ret %d, diff %zu)", an, bn,
               pat ? "all-ones" : "random", gpu_precomp_in_vram(P), ok, w);
      report(buf, good);
    }
  }
  /* fused sums: ns addends of mixed lengths (one all-ones, one with high zero limbs, one empty) */
  for (int ns = 1; ns <= 6; ns += 5) {
    std::vector<std::vector<uint64_t>> S(ns);
    std::vector<const uint64_t *> sp(ns);
    std::vector<size_t> sl(ns);
    for (int i = 0; i < ns; i++) {
      size_t l = i == 0 ? an_max : (i == 3 ? 0 : 1 + rnd() % an_max);
      S[i].resize(l + 1);
      fill(S[i].data(), l, i == 1 ? P_ONES : P_RAND);
      if (i == 2 && l > 3) S[i][l - 1] = S[i][l - 2] = 0;
      sp[i] = S[i].data(); sl[i] = l;
    }
    size_t ms = 0;
    for (int i = 0; i < ns; i++) if (sl[i] > ms) ms = sl[i];
    std::vector<uint64_t> sum(ms + 1, 0);
    for (int i = 0; i < ns; i++) {
      if (!sl[i]) continue;
      mp_limb_t c = mpn_add_n((mp_ptr)sum.data(), (mp_srcptr)sum.data(), (mp_srcptr)sp[i], (mp_size_t)sl[i]);
      if (c) mpn_add_1((mp_ptr)sum.data() + sl[i], (mp_srcptr)sum.data() + sl[i], (mp_size_t)(ms + 1 - sl[i]), c);
    }
    size_t sn = ms + 1;
    while (sn && !sum[sn - 1]) sn--;
    std::vector<uint64_t> r(sn + bn + 1, 0), z(ms + 1 + bn, 0xABCDull);
    if (sn) gmp_mul(r.data(), sum.data(), sn, b.data(), bn);
    size_t rn = sn + bn;
    while (rn && !r[rn - 1]) rn--;
    size_t zn = 999;
    bool fits = sn <= an_max;
    int ok = gpu_mul_precomp_sum(z.data(), &zn, sp.data(), sl.data(), ns, P);
    bool good = fits ? (ok && zn == rn && eq(z.data(), r.data(), rn, nullptr)) : true;
    snprintf(buf, sizeof buf, "gpu_mul_precomp_sum ns=%d ms=%zu (ret %d, zn %zu vs %zu)", ns, ms, ok, zn, rn);
    report(buf, good);
  }
  gpu_precomp_free(P);
}

/* ------------------------------------------------------------------ Bailey + CRT tests */
static void test_bailey_shape(size_t l1, size_t l2, size_t Rx, size_t Rout, int pi) {
  const uint64_t p = gpu_ntt_prime(pi);
  const size_t C = (size_t)1 << l2, nb = (Rx > Rout ? Rx : Rout) * C;
  std::vector<uint64_t> x(nb, 0), y, g, h;
  for (size_t i = 0; i < Rx * C; i++) x[i] = (i % 97 == 5) ? ~0ull : rnd();     /* include >= p inputs */
  y = x; g = x;
  gnref_fwd(y.data(), l1, l2, Rx, Rout, p);
  int ok = gpu_bailey_fwd(g.data(), l1, l2, Rx, Rout, pi);
  size_t w = 0;
  char buf[200];
  snprintf(buf, sizeof buf, "gpu_bailey_fwd l1=%zu l2=%zu Rx=%zu Rout=%zu p%d (ret %d, diff %zu)", l1, l2, Rx, Rout,
           pi, ok, w);
  bool good = ok && eq(g.data(), y.data(), Rout * C, &w);
  if (!good) snprintf(buf, sizeof buf, "gpu_bailey_fwd l1=%zu l2=%zu Rx=%zu Rout=%zu p%d (ret %d, diff %zu)", l1, l2,
                      Rx, Rout, pi, ok, w);
  report(buf, good);
  /* mul_inv: a random "transform" times a random bhat */
  std::vector<uint64_t> A(Rout * C), B(Rout * C);
  for (size_t i = 0; i < Rout * C; i++) { A[i] = rnd() % p; B[i] = rnd() % p; }
  std::vector<uint64_t> A2 = A;
  gnref_mul_inv(A.data(), B.data(), l1, l2, Rout, p);
  ok = gpu_bailey_mul_inv(A2.data(), B.data(), l1, l2, Rout, pi);
  good = ok && eq(A2.data(), A.data(), Rout * C, &w);
  snprintf(buf, sizeof buf, "gpu_bailey_mul_inv l1=%zu l2=%zu Rout=%zu p%d (ret %d, diff %zu)", l1, l2, Rout, pi, ok, w);
  report(buf, good);
}
/* a full product through the Bailey primitives (the out-of-core recipe) vs GMP */
static void test_bailey_product(size_t an, size_t bn, int pat) {
  size_t zl = an + bn - 1;
  unsigned L = 0; while (((size_t)1 << L) < zl) L++;
  if (L < 4) L = 4;
  size_t l2 = (L + 1) / 2, l1 = L - l2, C = (size_t)1 << l2, R = (size_t)1 << l1;
  size_t Rout = (zl + C - 1) / C; if (Rout > R) Rout = R;
  size_t nb = Rout * C;
  std::vector<uint64_t> a(an), b(bn), z(an + bn), r(an + bn), x(nb), y(nb), res[3];
  fill(a.data(), an, pat); fill(b.data(), bn, pat == P_ONES ? P_ONES : P_RAND);
  int ok = 1;
  for (int pi = 0; ok && pi < 3; pi++) {
    const uint64_t p = gpu_ntt_prime(pi);
    std::fill(x.begin(), x.end(), 0); std::fill(y.begin(), y.end(), 0);
    for (size_t i = 0; i < an; i++) x[i] = a[i] % p;
    for (size_t i = 0; i < bn; i++) y[i] = b[i] % p;
    ok = gpu_bailey_fwd(x.data(), l1, l2, (an + C - 1) / C, Rout, pi) &&
         gpu_bailey_fwd(y.data(), l1, l2, (bn + C - 1) / C, Rout, pi) &&
         gpu_bailey_mul_inv(x.data(), y.data(), l1, l2, Rout, pi);
    res[pi].assign(x.begin(), x.begin() + zl);
  }
  if (ok) ok = gpu_crt3_carry(z.data(), an + bn, res[0].data(), res[1].data(), res[2].data(), zl);
  gmp_mul(r.data(), a.data(), an, b.data(), bn);
  size_t w = 0;
  bool good = ok && eq(z.data(), r.data(), an + bn, &w);
  char buf[200];
  snprintf(buf, sizeof buf, "bailey product %zux%zu %s l1=%zu l2=%zu Rout=%zu (ret %d, diff %zu)", an, bn, PATN[pat],
           l1, l2, Rout, ok, w);
  report(buf, good);
}
static void test_crt(size_t len, size_t zn, int maxres) {
  uint64_t P[3] = {gpu_ntt_prime(0), gpu_ntt_prime(1), gpu_ntt_prime(2)};
  std::vector<uint64_t> r[3];
  for (int i = 0; i < 3; i++) {
    r[i].resize(len);
    for (size_t j = 0; j < len; j++) r[i][j] = maxres ? (j % 5 == 4 ? ~0ull : P[i] - 1) : rnd();
  }
  std::vector<uint64_t> z(zn + 1, 0x1234), ref(zn + 1, 0x1234);
  gnref_crt3_carry(ref.data(), zn, r[0].data(), r[1].data(), r[2].data(), len, P);
  int ok = gpu_crt3_carry(z.data(), zn, r[0].data(), r[1].data(), r[2].data(), len);
  size_t w = 0;
  bool good = ok && eq(z.data(), ref.data(), zn + 1, &w);
  char buf[160];
  snprintf(buf, sizeof buf, "gpu_crt3_carry len=%zu zn=%zu %s (ret %d, diff %zu)", len, zn, maxres ? "max" : "random",
           ok, w);
  report(buf, good);
}
static void tests_bailey(void) {
  printf("[bailey] layout vs reference\n"); fflush(stdout);
  const size_t sh[][4] = {{3, 3, 8, 8},    {4, 3, 5, 11},   {5, 4, 1, 1},     {6, 5, 13, 37},   {8, 6, 100, 200},
                          {9, 8, 300, 333}, {10, 9, 1, 513}, {11, 3, 2047, 2047}, {12, 10, 1000, 1500}, {3, 13, 3, 5},
                          {7, 14, 64, 128}, {13, 9, 4096, 8191}, {6, 12, 64, 33}, {14, 4, 9000, 16384}};
  for (auto &s : sh)
    for (int pi = 0; pi < 3; pi++) test_bailey_shape(s[0], s[1], s[2], s[3], pi);
  printf("[bailey] products through fwd/mul_inv/crt3 vs GMP\n"); fflush(stdout);
  const size_t ps[][2] = {{1000, 631}, {4096, 4096}, {65536, 41348}, {100003, 7}, {262144, 165393}};
  for (auto &s : ps) for (int pat = 0; pat < 3; pat++) test_bailey_product(s[0], s[1], pat);
  printf("[crt3] vs reference\n"); fflush(stdout);
  const size_t cs[][2] = {{1, 1}, {5, 9}, {16, 16}, {17, 40}, {1000, 1000}, {1024, 1023}, {4097, 9000},
                          {100000, 100001}, {1 << 20, (1 << 20) + 2}, {300000, 200000}};
  for (auto &c : cs) for (int m = 0; m < 2; m++) test_crt(c[0], c[1], m);
}

static void tests_products(size_t maxK) {
  printf("[mul] gpu_ntt_mul vs GMP mpn_mul\n"); fflush(stdout);
  const size_t small[][2] = {{1, 1}, {1, 2}, {2, 1}, {3, 5}, {17, 1}, {100, 37}, {1023, 1}, {1024, 1024}, {4095, 1},
                             {2049, 2048}, {5000, 3}};
  for (auto &s : small) for (int pa = 0; pa < 2; pa++) test_mul(s[0], s[1], pa ? P_ONES : P_RAND, pa ? P_ONES : P_RAND, false);
  for (size_t K = 1024; K <= maxK; K *= 4) {
    for (int pa = 0; pa < NPAT; pa++) test_mul(K, K, pa, pa == P_ZERO ? P_RAND : pa, false);
    test_mul(K, (size_t)(K / 1.585), P_RAND, P_RAND, false);         /* the Hydra 1:1.585 shape */
    test_mul(K, (size_t)(K / 1.585), P_ONES, P_ONES, false);
    test_mul(K + 3, K / 3 + 1, P_ALT, P_ONES, false);
    test_mul(K, K, P_ONES, P_ONES, true);
    test_mul(K, K, P_RAND, P_RAND, true);
    printf("  K=%zu done (pass %ld fail %ld)\n", K, g_pass, g_fail); fflush(stdout);
  }
  printf("[precomp] gpu_mul_precomp / gpu_mul_precomp_sum vs GMP\n"); fflush(stdout);
  for (size_t K = 1024; K <= maxK; K *= 16) {
    test_precomp(K, (size_t)(K / 1.585), 1);
    test_precomp(K, K, 0);
  }
  /* concurrent callers */
  printf("[threads] 4 threads x 6 products\n"); fflush(stdout);
  std::vector<std::thread> th;
  std::vector<int> bad(4, 0);
  for (int t = 0; t < 4; t++)
    th.emplace_back([t, &bad] {
      uint64_t s = 0x1234567ull * (t + 1);
      for (int it = 0; it < 6; it++) {
        size_t an = 3000 + 7919 * (size_t)(t * 6 + it), bn = an / 2 + 11;
        std::vector<uint64_t> a(an), b(bn), z(an + bn), r(an + bn);
        for (auto &v : a) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; v = s; }
        for (auto &v : b) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; v = s; }
        gmp_mul(r.data(), a.data(), an, b.data(), bn);
        if (!gpu_ntt_mul(z.data(), a.data(), an, b.data(), bn) || z != r) bad[t]++;
      }
    });
  for (auto &x : th) x.join();
  for (int t = 0; t < 4; t++) report("concurrent gpu_ntt_mul", bad[t] == 0);
}

/* ------------------------------------------------------------------ benchmarks */
#ifdef HAVE_FLINT
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <flint/thread_support.h>
static double flint_time(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn, int threads) {
  flint_set_num_threads(threads);
  flint_mpn_mul((mp_ptr)z, (mp_srcptr)a, (mp_size_t)an, (mp_srcptr)b, (mp_size_t)bn);   /* warm-up */
  double t0 = now();
  flint_mpn_mul((mp_ptr)z, (mp_srcptr)a, (mp_size_t)an, (mp_srcptr)b, (mp_size_t)bn);
  return now() - t0;
}
#endif
/* columns: wall = pinned operands; pageable = malloc'd operands (what the engine passes); h2d / kern / d2h = the
 * critical path split (input copies until the last operand is on the device, the remaining compute, the result
 * copy); pre = gpu_mul_precomp with the transform of b in VRAM; Mlimb/s = output limbs per second (pinned);
 * pcie% = share of wall on the PCIe critical path; flint1 / flintN = FLINT flint_mpn_mul on 1 / all host threads;
 * x_core = flint1 / wall (CPU cores the GPU replaces at this size, on this host). */
static void bench(const std::vector<size_t> &Ks, double ratio) {
  printf("%10s %10s %9s %9s %8s %8s %8s %9s %8s %6s %9s %9s %7s %6s\n", "an", "bn", "wall_ms", "pageable", "h2d_ms",
         "kern_ms", "d2h_ms", "pre_ms", "Mlimb/s", "pcie%", "flint1_ms", "flintN_ms", "x_core", "exact");
  for (size_t K : Ks) {
    size_t an = K, bn = (size_t)(K / ratio);
    if (bn < 1) bn = 1;
    std::vector<uint64_t> a(an), b(bn), z(an + bn);
    fill(a.data(), an, P_RAND); fill(b.data(), bn, P_RAND);
    uint64_t *pa = (uint64_t *)gpu_pinned_alloc(an * 8), *pb = (uint64_t *)gpu_pinned_alloc(bn * 8),
             *pz = (uint64_t *)gpu_pinned_alloc((an + bn) * 8);
    memcpy(pa, a.data(), an * 8); memcpy(pb, b.data(), bn * 8);
    gpu_ntt_mul(pz, pa, an, pb, bn);                      /* warm-up (allocations, tables) */
    int reps = K <= (1u << 20) ? 20 : (K <= (1u << 24) ? 5 : 2);
    gpu_ntt_reset_stats();
    double t0 = now();
    for (int i = 0; i < reps; i++) gpu_ntt_mul(pz, pa, an, pb, bn);
    double wall = (now() - t0) / reps;
    unsigned long nm, np; double tt, th, tk, td;
    gpu_ntt_stats(&nm, &np, &tt, &th, &tk, &td);
    gpu_ntt_mul(z.data(), a.data(), an, b.data(), bn);
    t0 = now();
    for (int i = 0; i < reps; i++) gpu_ntt_mul(z.data(), a.data(), an, b.data(), bn);
    double tpg = (now() - t0) / reps;
    gpu_precomp_t *P = gpu_precomp_init(pb, bn, an, 1);
    double tpre = 0;
    if (P) {
      gpu_mul_precomp(pz, pa, an, P);
      t0 = now();
      for (int i = 0; i < reps; i++) gpu_mul_precomp(pz, pa, an, P);
      tpre = (now() - t0) / reps;
      gpu_precomp_free(P);
    }
    gpu_ntt_mul(pz, pa, an, pb, bn);
    double f1 = 0, fN = 0;
    bool ex = true;
    std::vector<uint64_t> r(an + bn);
#ifdef HAVE_FLINT
    f1 = flint_time(r.data(), a.data(), an, b.data(), bn, 1);
    fN = flint_time(r.data(), a.data(), an, b.data(), bn, (int)std::thread::hardware_concurrency());
    ex = memcmp(r.data(), pz, (an + bn) * 8) == 0;
#else
    if (K <= ((size_t)1 << 24)) { gmp_mul(r.data(), a.data(), an, b.data(), bn); ex = memcmp(r.data(), pz, (an + bn) * 8) == 0; }
#endif
    printf("%10zu %10zu %9.3f %9.3f %8.3f %8.3f %8.3f %9.3f %8.1f %6.1f %9.1f %9.1f %7.1f %6s\n", an, bn, wall * 1e3,
           tpg * 1e3, th / reps * 1e3, tk / reps * 1e3, td / reps * 1e3, tpre * 1e3, (an + bn) / wall / 1e6,
           100.0 * (th + td) / reps / wall, f1 * 1e3, fN * 1e3, f1 > 0 ? f1 / wall : 0.0, ex ? "yes" : "NO");
    fflush(stdout);
    if (!ex) g_fail++;
    gpu_pinned_free(pa); gpu_pinned_free(pb); gpu_pinned_free(pz);
  }
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "test";
  if (gpu_ntt_init(0) != 0) { fprintf(stderr, "gpu_ntt_init failed\n"); return 2; }
  printf("primes:");
  for (int i = 0; i < gpu_ntt_prime_count(); i++) printf(" 0x%016llx", (unsigned long long)gpu_ntt_prime(i));
  printf("  VRAM %.2f / %.2f GB free\n", gpu_ntt_vram_free() / 1e9, gpu_ntt_vram_total() / 1e9);
  if (!strcmp(mode, "test")) {
    size_t maxK = argc > 2 ? strtoull(argv[2], 0, 10) : ((size_t)1 << 22);
    double t0 = now();
    tests_bailey();
    tests_products(maxK);
    printf("tests: %ld passed, %ld failed (%.1f s)\n", g_pass, g_fail, now() - t0);
  } else if (!strcmp(mode, "bailey")) {
    tests_bailey();
    printf("tests: %ld passed, %ld failed\n", g_pass, g_fail);
  } else if (!strcmp(mode, "mul")) {
    size_t maxK = argc > 2 ? strtoull(argv[2], 0, 10) : ((size_t)1 << 22);
    tests_products(maxK);
    printf("tests: %ld passed, %ld failed\n", g_pass, g_fail);
  } else if (!strcmp(mode, "bshape") && argc >= 6) {    /* one Bailey shape on all three primes */
    for (int pi = 0; pi < 3; pi++)
      test_bailey_shape(strtoull(argv[2], 0, 10), strtoull(argv[3], 0, 10), strtoull(argv[4], 0, 10),
                        strtoull(argv[5], 0, 10), pi);
    printf("tests: %ld passed, %ld failed\n", g_pass, g_fail);
  } else if (!strcmp(mode, "bprod") && argc >= 4) {     /* one product through the Bailey primitives */
    for (int pat = 0; pat < 2; pat++) test_bailey_product(strtoull(argv[2], 0, 10), strtoull(argv[3], 0, 10), pat);
    printf("tests: %ld passed, %ld failed\n", g_pass, g_fail);
  } else if (!strcmp(mode, "one") && argc >= 4) {       /* one gpu_ntt_mul vs GMP: an bn [pattern 0..5] */
    int pat = argc > 4 ? atoi(argv[4]) % NPAT : P_RAND;
    double t0 = now();
    test_mul(strtoull(argv[2], 0, 10), strtoull(argv[3], 0, 10), pat, pat == P_ZERO ? P_RAND : pat, false);
    printf("tests: %ld passed, %ld failed (%.1f s)\n", g_pass, g_fail, now() - t0);
  } else if (!strcmp(mode, "churn")) {                 /* a big product's cached workspace must not block VRAM */
    test_mul((size_t)1 << 26, (size_t)1 << 26, P_RAND, P_RAND, false);
    size_t bn = (size_t)1 << 27;
    std::vector<uint64_t> b(bn);
    fill(b.data(), bn, P_RAND);
    size_t fr0 = gpu_ntt_vram_free();
    gpu_precomp_t *P = gpu_precomp_init(b.data(), bn, ((size_t)1 << 29) - bn, 1);
    printf("  free before %.2f GB, precomp %.2f GB in_vram %d\n", fr0 / 1e9, gpu_precomp_bytes(P) / 1e9,
           gpu_precomp_in_vram(P));
    report("precomp in VRAM after a cached big product", P && gpu_precomp_in_vram(P));
    size_t an = 1000000;
    std::vector<uint64_t> a(an), z(an + bn), r(an + bn);
    fill(a.data(), an, P_ONES);
    gmp_mul(r.data(), b.data(), bn, a.data(), an);
    int ok = P ? gpu_mul_precomp(z.data(), a.data(), an, P) : 0;
    printf("  gpu_mul_precomp with 12 GB cached transform: ret %d\n", ok);
    if (ok) report("gpu_mul_precomp beside a 12 GB transform", z == r);
    gpu_precomp_free(P);
    test_mul((size_t)1 << 25, (size_t)1 << 24, P_ONES, P_ONES, false);
    printf("tests: %ld passed, %ld failed\n", g_pass, g_fail);
  } else if (!strcmp(mode, "bench")) {
    std::vector<size_t> Ks;
    double ratio = 1.0;
    for (int i = 2; i < argc; i++) {
      if (!strncmp(argv[i], "ratio=", 6)) ratio = atof(argv[i] + 6);
      else Ks.push_back(strtoull(argv[i], 0, 10));
    }
    if (Ks.empty()) for (size_t K = 1 << 14; K <= ((size_t)1 << 26); K *= 4) Ks.push_back(K);
    bench(Ks, ratio > 0 ? ratio : 1.0);
  } else {
    fprintf(stderr, "usage: bench_ntt test [maxK] | mul [maxK] | one an bn [pat] | bailey | bshape l1 l2 Rx Rout | bprod an bn | bench [ratio=r] [K ...]\n");
    return 2;
  }
  gpu_ntt_shutdown();
  return g_fail ? 1 : 0;
}
