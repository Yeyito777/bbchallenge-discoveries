// hydra_v1.c (frozen v1 for comparisons): exact H^N(x), H(n) = floor(3n/2), on raw limb arrays (no mpz size cap).
//   H^k(2^k q + r) = 3^k q + H^k(r)   and   H^k = H^(k-j) o H^j
// Every step count above the leaf is a multiple of 64, so every split is a limb boundary (no shifts).
//   A(x, K):  K*64 steps on any x:      x = [r | q],  out = q * 3^(64K) + B(r, K)
//   B(r, K):  r < 2^(64K):              out = A(A(r, K1), K - K1)
// At depths whose K >= PARK the product q*3^(64K) runs on that depth's worker thread while the main
// thread recurses into B(r, K); each depth has one node in flight at a time, so one worker per depth.
// Leaves (K <= LEAFK) use a TB-bit table: x = (x >> TB) * 3^TB + T[x mod 2^TB].
// Truncated mode (-b L): out = H^N(x) mod 2^(64L), using H^k(x) mod 2^j = H^k(x mod 2^(k+j)) mod 2^j.
//
// usage: hydra [-n N | E] [-x X] [-o FILE] [-b LIMBS] [-t THREADS] [-p PARK] [-l LEAFK] [-a ALPHA] [-w WTHREADS] [-v]
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <x86intrin.h>
#else
static inline unsigned long long __rdtsc(void) { unsigned long long v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static inline void _mm_pause(void) { __asm__ volatile("yield"); }
#endif

typedef mp_limb_t limb;
typedef unsigned __int128 u128;
#define MAXD 64
#define TB 16
#define TMASK ((1u << TB) - 1)

static uint64_t LEAFK = 1, PARK = 1u << 14, WTH = 8;
static double ALPHA = 0.5;
static int VERB = 0;
static uint32_t TAB[1u << TB];
static limb TC;                                  // 3^TB

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void *xalloc(size_t limbs) {
  void *p = malloc(limbs * sizeof(limb) + 64);
  if (!p) { fprintf(stderr, "out of memory (%zu limbs)\n", limbs); exit(1); }
  return p;
}
static size_t norm(const limb *x, size_t n) { while (n && !x[n - 1]) n--; return n; }

// ---- products --------------------------------------------------------------------------------
static void mul(limb *z, const limb *a, size_t an, const limb *b, size_t bn) {   // z = a*b, an+bn limbs
  if (an < bn) { const limb *t = a; a = b; b = t; size_t s = an; an = bn; bn = s; }
  flint_mpn_mul(z, a, an, b, bn);
}
// x[0..*xn) += y[0..yn), result normalized; x has room for max(*xn, yn) + 1 limbs.
static void add_into(limb *x, size_t *xn, const limb *y, size_t yn) {
  size_t n = *xn;
  if (!yn) return;
  if (!n) { memcpy(x, y, yn * sizeof(limb)); *xn = yn; return; }
  limb c;
  if (yn >= n) { c = mpn_add(x, y, yn, x, n); n = yn; } else c = mpn_add(x, x, n, y, yn);
  x[n] = c; *xn = n + (c != 0);
}

// ---- powers of three, per depth ----------------------------------------------------------------
typedef struct { uint64_t K; limb *p; size_t n; } pw_t;
static pw_t PW[MAXD][256]; static int NPW[MAXD];
static uint64_t KMAX[MAXD], KMIN[MAXD]; static int DEPTH;   // deepest depth used
static int is_leaf(uint64_t K) { return K <= LEAFK; }
static uint64_t split(uint64_t K) { uint64_t a = (uint64_t)(K * ALPHA); return a < 1 ? 1 : a >= K ? K - 1 : a; }

static void plan(int d, uint64_t K) {
  if (d >= MAXD) { fprintf(stderr, "too deep\n"); exit(1); }
  for (int i = 0; i < NPW[d]; i++) if (PW[d][i].K == K) return;
  if (NPW[d] == 256) { fprintf(stderr, "too many sizes at depth %d\n", d); exit(1); }
  PW[d][NPW[d]++].K = K;
  if (!KMIN[d] || K < KMIN[d]) KMIN[d] = K;
  if (K > KMAX[d]) KMAX[d] = K;
  if (d > DEPTH) DEPTH = d;
  if (is_leaf(K)) return;
  uint64_t k1 = split(K);
  plan(d + 1, k1); plan(d + 1, K - k1);
}
// 3^(64K) as limbs, memoized by K (the per-depth slots point into this list)
static pw_t POW[4096]; static int NPOW;
static void pow3(uint64_t K, limb **pp, size_t *pn) {            // computes 3^(64K) by squaring from 3^(64*floor(K/2))
  for (int i = 0; i < NPOW; i++) if (POW[i].K == K) { *pp = POW[i].p; *pn = POW[i].n; return; }
  size_t cap = (size_t)(K * 1.5849625007211562) + 3;
  limb *p = xalloc(cap); size_t n;
  if (K == 1) { mpz_t t; mpz_init(t); mpz_ui_pow_ui(t, 3, 64); n = mpz_size(t); mpn_copyi(p, mpz_limbs_read(t), n); mpz_clear(t); }
  else {
    limb *h; size_t hn; pow3(K / 2, &h, &hn);
    mul(p, h, hn, h, hn); n = norm(p, 2 * hn);
    if (K & 1) { limb *o; size_t on; pow3(1, &o, &on); limb *t = xalloc(n + on); mul(t, p, n, o, on); n = norm(t, n + on); mpn_copyi(p, t, n); free(t); }
  }
  if (NPOW == 4096) { fprintf(stderr, "pow cache full\n"); exit(1); }
  POW[NPOW].K = K; POW[NPOW].p = p; POW[NPOW].n = n; NPOW++;
  *pp = p; *pn = n;
}
static inline void getpow(int d, uint64_t K, limb **p, size_t *n) {
  for (int i = 0; i < NPW[d]; i++) if (PW[d][i].K == K) { *p = PW[d][i].p; *n = PW[d][i].n; return; }
  fprintf(stderr, "missing pow d=%d K=%lu\n", d, (unsigned long)K); exit(1);
}

// ---- per-depth workers -------------------------------------------------------------------------
typedef struct {
  _Atomic int st;                     // 0 idle, 1 job, 2 done
  const limb *a, *b; size_t an, bn; limb *z;
  pthread_t th; int d;
  uint64_t cyc_mul, cyc_wait, nmul;
  char pad[64];
} worker_t;
static worker_t W[MAXD];
static limb *TBUF[MAXD], *TMP[MAXD];
static uint64_t CYC_ADD[MAXD], CYC_MULI[MAXD], NNODE[MAXD];
static void fwait(_Atomic int *a, int v) { syscall(SYS_futex, a, FUTEX_WAIT_PRIVATE, v, NULL, NULL, 0); }
static void fwake(_Atomic int *a) { syscall(SYS_futex, a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }
static int wait_for(_Atomic int *a, int want) {        // spin, then sleep; returns 1 if it had to sleep
  for (int i = 0; i < 20000; i++) { if (atomic_load_explicit(a, memory_order_acquire) == want) return 0; _mm_pause(); }
  int v;
  while ((v = atomic_load_explicit(a, memory_order_acquire)) != want) fwait(a, v);
  return 1;
}
static void *worker_main(void *arg) {
  worker_t *w = arg;
  _flint_set_num_workers((int)WTH - 1);
  for (;;) {
    wait_for(&w->st, 1);
    uint64_t t0 = __rdtsc();
    mul(w->z, w->a, w->an, w->b, w->bn);
    w->cyc_mul += __rdtsc() - t0; w->nmul++;
    atomic_store_explicit(&w->st, 2, memory_order_release); fwake(&w->st);
  }
  return 0;
}

// ---- leaf --------------------------------------------------------------------------------------
static size_t rounds(limb *x, size_t n, uint64_t R) {    // R rounds of TB steps, in place
  if (n == 1) {                                          // single limb: run in 128 bits while it fits
    u128 t = x[0];
    while (R && (t >> 100) == 0) { t = (t >> TB) * TC + TAB[(uint32_t)t & TMASK]; R--; }
    x[0] = (limb)t; x[1] = (limb)(t >> 64); n = x[1] ? 2 : 1;
    if (!R) return norm(x, n);
  }
  for (; R; R--) {
    if (!n) return 0;
    limb c = TAB[x[0] & TMASK];
    size_t i = 0;
    for (; i + 1 < n; i++) { limb s = (x[i] >> TB) | (x[i + 1] << (64 - TB)); u128 p = (u128)s * TC + c; x[i] = (limb)p; c = (limb)(p >> 64); }
    u128 p = (u128)(x[n - 1] >> TB) * TC + c; x[n - 1] = (limb)p; c = (limb)(p >> 64);
    if (c) x[n++] = c;
    n = norm(x, n);
  }
  return n;
}

// ---- recursion ---------------------------------------------------------------------------------
static size_t B(int d, const limb *r, size_t rn, uint64_t K, limb *out, size_t bl);
// out = H^(64K)(in) [mod 2^(64 bl) if bl]; out must not alias in. Returns normalized length.
static size_t A(int d, const limb *in, size_t n, uint64_t K, limb *out, size_t bl) {
  if (bl) { if (n > K + bl) n = norm(in, K + bl); if (bl >= n + (size_t)(K * 0.5849625007211562) + 2) bl = 0; }
  limb *p = 0; size_t pn = 0, qn = n > K ? n - K : 0, rn = n > K ? norm(in, K) : n;
  const limb *q = in + K;
  if (qn) { getpow(d, K, &p, &pn); if (bl && pn > bl) pn = norm(p, bl); if (bl && qn > bl) qn = norm(q, bl); }
  size_t on;
  if (is_leaf(K)) {
    memcpy(out, in, rn * sizeof(limb));
    on = rounds(out, rn, K * (64 / TB));
    if (bl && on > bl) on = norm(out, bl);
    if (qn && pn) {
      limb *t = TBUF[d]; mul(t, q, qn, p, pn); size_t tn = norm(t, qn + pn);
      if (bl && tn > bl) tn = norm(t, bl);
      add_into(out, &on, t, tn);
    }
  } else if (qn && pn && K >= PARK) {
    worker_t *w = &W[d];
    w->a = q; w->an = qn; w->b = p; w->bn = pn; w->z = TBUF[d];
    atomic_store_explicit(&w->st, 1, memory_order_release); fwake(&w->st);
    on = B(d, in, rn, K, out, bl);
    uint64_t t0 = __rdtsc();
    wait_for(&w->st, 2); atomic_store_explicit(&w->st, 0, memory_order_relaxed);
    uint64_t t1 = __rdtsc(); w->cyc_wait += t1 - t0;
    size_t tn = norm(TBUF[d], qn + pn); if (bl && tn > bl) tn = norm(TBUF[d], bl);
    add_into(out, &on, TBUF[d], tn);
    CYC_ADD[d] += __rdtsc() - t1;
  } else {
    if (qn && pn) {
      uint64_t t0 = __rdtsc();
      mul(TBUF[d], q, qn, p, pn);
      CYC_MULI[d] += __rdtsc() - t0;
    }
    on = B(d, in, rn, K, out, bl);
    if (qn && pn) {
      uint64_t t1 = __rdtsc();
      size_t tn = norm(TBUF[d], qn + pn); if (bl && tn > bl) tn = norm(TBUF[d], bl);
      add_into(out, &on, TBUF[d], tn);
      CYC_ADD[d] += __rdtsc() - t1;
    }
  }
  if (bl && on > bl) on = norm(out, bl);
  NNODE[d]++;
  return on;
}
static size_t B(int d, const limb *r, size_t rn, uint64_t K, limb *out, size_t bl) {
  if (!rn) return 0;
  uint64_t k1 = split(K);
  size_t m = A(d + 1, r, rn, k1, TMP[d], bl ? bl + (K - k1) : 0);
  return A(d + 1, TMP[d], m, K - k1, out, bl);
}

int main(int argc, char **argv) {
  uint64_t N = 0, X = 10; const char *outf = 0; size_t BL = 0; int TH = 1;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-n")) N = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-x")) X = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-o")) outf = argv[++i];
    else if (!strcmp(argv[i], "-b")) BL = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-t")) TH = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-p")) PARK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-l")) LEAFK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-a")) ALPHA = atof(argv[++i]);
    else if (!strcmp(argv[i], "-w")) WTH = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-v")) VERB = 1;
    else if (argv[i][0] != '-') N = 1ULL << atoi(argv[i]);
    else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
  }
  TC = 1; for (int i = 0; i < TB; i++) TC *= 3;
  for (uint32_t r = 0; r <= TMASK; r++) { uint64_t t = r; for (int i = 0; i < TB; i++) t += t >> 1; TAB[r] = (uint32_t)t; }
  double t0 = now();
  // N = 64*K + rem: rem single steps first, on a 128-bit value
  uint64_t K = N / 64, rem = N % 64;
  u128 x0 = X; for (uint64_t i = 0; i < rem; i++) x0 += x0 >> 1;
  limb *out; size_t on;
  flint_set_num_threads(TH > 1 ? TH : 1);
  _flint_set_num_workers(0);
  if (!K) { out = xalloc(2); out[0] = (limb)x0; out[1] = (limb)(x0 >> 64); on = norm(out, 2); }
  else {
    plan(0, K);
    _flint_set_num_workers(TH - 1);
    for (int d = 0; d <= DEPTH; d++) for (int i = 0; i < NPW[d]; i++) pow3(PW[d][i].K, &PW[d][i].p, &PW[d][i].n);
    _flint_set_num_workers(0);
    // buffer bounds: input to A at depth d is at most INMAX[d] limbs
    size_t inmax[MAXD + 1];
    inmax[0] = 2;
    for (int d = 0; d <= DEPTH; d++) {
      size_t pmax = 0; for (int i = 0; i < NPW[d]; i++) if (PW[d][i].n > pmax) pmax = PW[d][i].n;
      TBUF[d] = xalloc(inmax[d] + pmax + 4);
      size_t tmpn = KMAX[d] + (size_t)(KMAX[d] * 0.5849625007211562) + 8;
      TMP[d] = xalloc(tmpn);
      inmax[d + 1] = tmpn > KMAX[d] ? tmpn : KMAX[d];
      if (KMAX[d] >= PARK && !is_leaf(KMAX[d])) { W[d].d = d; pthread_create(&W[d].th, 0, worker_main, &W[d]); }
    }
    size_t ocap = 2 + (size_t)(K * 0.5849625007211562) + 8;
    out = xalloc(ocap);
    limb xin[2] = {(limb)x0, (limb)(x0 >> 64)};
    double t1 = now();
    if (VERB) fprintf(stderr, "plan+pow3 %.3f s, depth %d\n", t1 - t0, DEPTH);
    on = A(0, xin, norm(xin, 2), K, out, BL);
  }
  double t2 = now();
  if (BL && on > BL) on = norm(out, BL);
  size_t bits = on ? on * 64 - __builtin_clzll(out[on - 1]) : 0;
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  printf("N=%llu bits=%zu mod4=%lu time=%.3f maxrss_mb=%.1f\n", (unsigned long long)N, bits, on ? (unsigned long)(out[0] & 3) : 0, t2 - t0, ru.ru_maxrss / 1024.0);
  if (VERB) {
    double ghz; { uint64_t c0 = __rdtsc(); double s = now(); while (now() - s < 0.05); ghz = (__rdtsc() - c0) / (now() - s) / 1e9; }
    fprintf(stderr, "depth  Kmax       nodes        inline_mul_s  add_s   worker_mul_s  main_wait_s\n");
    for (int d = 0; d <= DEPTH; d++)
      fprintf(stderr, "%3d %12lu %12lu %10.3f %10.3f %10.3f %10.3f\n", d, (unsigned long)KMAX[d], (unsigned long)NNODE[d],
              CYC_MULI[d] / ghz / 1e9, CYC_ADD[d] / ghz / 1e9, W[d].cyc_mul / ghz / 1e9, W[d].cyc_wait / ghz / 1e9);
  }
  if (outf) {
    FILE *f = fopen(outf, "wb");
    size_t nb = on * 8; const unsigned char *b = (const unsigned char *)out;   // little-endian host
    while (nb && !b[nb - 1]) nb--;
    fwrite(b, 1, nb, f); fclose(f);
  }
  return 0;
}
