// kary.c: H^N(x), H(n) = floor(3n/2), with k-ary splits (OPT lane prototype, single thread).
//   H^k(2^k q + r) = 3^k q + H^k(r)  and  H^K = H^(K_k) o ... o H^(K_1)  (K_1 + ... + K_k = K)
// Steps above the leaf are multiples of 64 (limb-aligned splits). A node of K limbs splits into 3 children
// with fractions F3 (default 0.283/0.331/0.386) when K >= T3 limbs, else into 2 halves.
//   A(x, K): x = [r | q], out = q * 3^(64K) + B(r, K);  B(r, K) = A(...A(r, K_1)..., K_k)
// usage: kary [-n N | E] [-x X] [-o FILE] [-t3 T3] [-f a,b] [-v]     (-t3 0 = binary everywhere)
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>
typedef mp_limb_t limb;
typedef unsigned __int128 u128;
#define TB 16
#define TMASK ((1u << TB) - 1)
static uint32_t TAB[1u << TB]; static limb TC;
static uint64_t T3 = 0; static double F1 = 0.283, F2 = 0.331;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static size_t norm(const limb *x, size_t n) { while (n && !x[n - 1]) n--; return n; }
static void *xalloc(size_t l) { void *p = malloc(l * 8 + 64); if (!p) { fprintf(stderr, "oom\n"); exit(1); } return p; }

// powers 3^(64K), memoized
typedef struct { uint64_t K; limb *p; size_t n; } pw_t;
static int FDI = -1, FDC = -1; static uint64_t IMUL, CMUL, IPOW;
static uint64_t pcread(int fd);
#define PH 65536
static pw_t POW[PH]; static int NPOW;
static void pow3(uint64_t K, limb **pp, size_t *pn) {
  uint64_t h = (K * 0x9E3779B97F4A7C15ULL) >> 48;
  while (POW[h].K && POW[h].K != K) h = (h + 1) & (PH - 1);
  if (POW[h].K == K) { *pp = POW[h].p; *pn = POW[h].n; return; }
  uint64_t pi0 = pcread(FDI);
  mpz_t t; mpz_init(t); mpz_ui_pow_ui(t, 3, 64 * K);
  size_t n = mpz_size(t); limb *p = xalloc(n); mpn_copyi(p, mpz_limbs_read(t), n); mpz_clear(t);
  if (++NPOW > PH / 2) { fprintf(stderr, "pow cache full\n"); exit(1); }
  IPOW += pcread(FDI) - pi0;
  POW[h].K = K; POW[h].p = p; POW[h].n = n; *pp = p; *pn = n;
}
static double TMUL[64]; static uint64_t NMUL[64];
static int pcopen(uint64_t cfg) { struct perf_event_attr a; memset(&a, 0, sizeof a); a.type = PERF_TYPE_HARDWARE; a.size = sizeof a; a.config = cfg; a.exclude_kernel = 1; a.exclude_hv = 1;
  return (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0); }
static uint64_t pcread(int fd) { uint64_t v = 0; if (fd >= 0 && read(fd, &v, 8) != 8) v = 0; return v; }
static void mul(limb *z, const limb *a, size_t an, const limb *b, size_t bn, int d) {
  int tm = an + bn > 64; double t0 = tm ? now() : 0; uint64_t i0 = tm ? pcread(FDI) : 0, c0 = tm ? pcread(FDC) : 0;
  if (an < bn) { const limb *t = a; a = b; b = t; size_t s = an; an = bn; bn = s; }
  flint_mpn_mul(z, a, an, b, bn);
  if (tm) { TMUL[d] += now() - t0; NMUL[d]++; IMUL += pcread(FDI) - i0; CMUL += pcread(FDC) - c0; }
}
// leaf: R rounds of TB steps on x (in place), x has room
static size_t rounds(limb *x, size_t n, uint64_t R) {
  for (; R; R--) {
    if (!n) return 0;
    limb c = TAB[x[0] & TMASK]; size_t i = 0;
    for (; i + 1 < n; i++) { limb s = (x[i] >> TB) | (x[i + 1] << (64 - TB)); u128 p = (u128)s * TC + c; x[i] = (limb)p; c = (limb)(p >> 64); }
    u128 p = (u128)(x[n - 1] >> TB) * TC + c; x[n - 1] = (limb)p; c = (limb)(p >> 64);
    if (c) x[n++] = c;
    n = norm(x, n);
  }
  return n;
}
static size_t cap(uint64_t K, size_t n) { return n + (size_t)(K * 0.5849625007211562) + 4; }
static size_t B(int d, const limb *r, size_t rn, uint64_t K, limb *out);
// out = H^(64K)(in); out must not alias in; out has room cap(K, n)
static size_t A(int d, const limb *in, size_t n, uint64_t K, limb *out) {
  size_t rn = n > K ? norm(in, K) : n, qn = n > K ? n - K : 0;
  size_t on;
  if (K == 1) { memcpy(out, in, rn * 8); on = rounds(out, rn, 64 / TB); }
  else on = B(d, in, rn, K, out);
  if (qn) {
    limb *p; size_t pn; pow3(K, &p, &pn);
    limb *t = xalloc(qn + pn + 1); mul(t, in + K, qn, p, pn, d);
    size_t tn = norm(t, qn + pn);
    // out += t
    if (tn >= on) { limb c = mpn_add(out, t, tn, out, on); out[tn] = c; on = tn + (c != 0); }
    else { limb c = mpn_add(out, out, on, t, tn); out[on] = c; on += (c != 0); }
    free(t);
  }
  return on;
}
static size_t B(int d, const limb *r, size_t rn, uint64_t K, limb *out) {
  if (!rn) return 0;
  uint64_t ks[3]; int k;
  if (T3 && K >= T3) {
    ks[0] = (uint64_t)(K * F1 + 0.5); ks[1] = (uint64_t)(K * F2 + 0.5); if (!ks[0]) ks[0] = 1; if (!ks[1]) ks[1] = 1;
    ks[2] = K - ks[0] - ks[1]; k = 3;
  } else { ks[0] = K / 2; ks[1] = K - ks[0]; k = 2; }
  const limb *cur = r; size_t cn = rn; limb *buf = 0;
  for (int i = 0; i < k; i++) {
    limb *dst = (i == k - 1) ? out : xalloc(cap(ks[i], cn));
    size_t m = A(d + 1, cur, cn, ks[i], dst);
    if (buf) free(buf);
    buf = (i == k - 1) ? 0 : dst; cur = dst; cn = m;
  }
  return cn;
}
int main(int argc, char **argv) {
  uint64_t N = 0, X = 10; const char *outf = 0; int verb = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-n")) N = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-x")) X = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-o")) outf = argv[++i];
    else if (!strcmp(argv[i], "-t3")) T3 = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-f")) { sscanf(argv[++i], "%lf,%lf", &F1, &F2); }
    else if (!strcmp(argv[i], "-v")) verb = 1;
    else N = 1ULL << atoi(argv[i]);
  }
  TC = 1; for (int i = 0; i < TB; i++) TC *= 3;
  for (uint32_t r = 0; r <= TMASK; r++) { uint64_t t = r; for (int i = 0; i < TB; i++) t += t >> 1; TAB[r] = (uint32_t)t; }
  flint_set_num_threads(1);
  uint64_t K = N / 64, rem = N % 64;
  u128 x0 = X; for (uint64_t i = 0; i < rem; i++) x0 += x0 >> 1;
  limb xin[2] = {(limb)x0, (limb)(x0 >> 64)};
  limb *out = xalloc(cap(K, 2) + 2); size_t on;
  FDI = pcopen(PERF_COUNT_HW_INSTRUCTIONS); FDC = pcopen(PERF_COUNT_HW_CPU_CYCLES);
  uint64_t I0 = pcread(FDI), C0 = pcread(FDC);
  double t0 = now();
  if (!K) { out[0] = xin[0]; out[1] = xin[1]; on = norm(out, 2); }
  else on = A(0, xin, norm(xin, 2), K, out);
  double t1 = now(); uint64_t I1 = pcread(FDI), C1 = pcread(FDC);
  size_t bits = on ? on * 64 - __builtin_clzll(out[on - 1]) : 0;
  double tm = 0; for (int d = 0; d < 64; d++) tm += TMUL[d];
  printf("N=%llu bits=%zu mod4=%lu time=%.3f mul=%.3f Ginstr=%.2f Gcyc=%.2f mulGinstr=%.2f mulGcyc=%.2f powGinstr=%.2f npow=%d\n", (unsigned long long)N, bits, on ? (unsigned long)(out[0] & 3) : 0, t1 - t0, tm, (I1-I0)/1e9, (C1-C0)/1e9, IMUL/1e9, CMUL/1e9, IPOW/1e9, NPOW);
  if (verb) for (int d = 0; d < 64; d++) if (NMUL[d]) fprintf(stderr, "d=%2d muls=%10lu t=%.3f\n", d, (unsigned long)NMUL[d], TMUL[d]);
  if (outf) { FILE *f = fopen(outf, "wb"); size_t nb = on * 8; const unsigned char *b = (const unsigned char *)out; while (nb && !b[nb - 1]) nb--; fwrite(b, 1, nb, f); fclose(f); }
  return 0;
}
