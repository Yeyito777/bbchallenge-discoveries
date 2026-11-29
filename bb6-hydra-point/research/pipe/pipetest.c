// pipetest: pipe_A against the naive reference (naive/hydra_naive.c's hk(), the project's baseline) and, on a
// subset, against literal step-by-step iteration x <- x + (x >> 1).
//   pipetest [-S stages] [-c chunk] [-m mode] [-K kmax] [-n cases] [-s seed] [-p plain_every] [-l local0] [-cpu first]
// Every case: random K (a multiple of c, up to kmax), an input of a random kind and length (up to the capacity),
// and a chain of 1-4 nodes run back to back without touching the pipe in between.
#define _GNU_SOURCE
#include "pipe.h"
#include <gmp.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- reference: naive/hydra_naive.c hk() verbatim (cache enlarged) ----
#define BASE 64
typedef struct { uint64_t k; mpz_t v; } p3e;
static p3e cache[4096]; static int ncache;
static const mpz_t *pow3(uint64_t k) {
  for (int i = 0; i < ncache; i++) if (cache[i].k == k) return (const mpz_t *)&cache[i].v;
  if (ncache == 4096) { fprintf(stderr, "pow3 cache full\n"); exit(1); }
  cache[ncache].k = k; mpz_init(cache[ncache].v); mpz_ui_pow_ui(cache[ncache].v, 3, k);
  return (const mpz_t *)&cache[ncache++].v;
}
static void hk(mpz_t x, uint64_t k) {
  if (k <= BASE) { for (uint64_t i = 0; i < k; i++) { mpz_mul_ui(x, x, 3); mpz_fdiv_q_2exp(x, x, 1); } return; }
  mpz_t q; mpz_init(q);
  mpz_fdiv_q_2exp(q, x, k); mpz_fdiv_r_2exp(x, x, k);
  uint64_t k1 = k / 2;
  hk(x, k1); hk(x, k - k1);
  if (mpz_sgn(q)) mpz_addmul(x, q, *pow3(k));
  mpz_clear(q);
}
static void plain(mpz_t x, uint64_t k) { mpz_t t; mpz_init(t); for (uint64_t i = 0; i < k; i++) { mpz_fdiv_q_2exp(t, x, 1); mpz_add(x, x, t); } mpz_clear(t); }

static uint64_t R = 88172645463325252ull;
static uint64_t rnd(void) { R ^= R << 13; R ^= R >> 7; R ^= R << 17; return R; }
static uint64_t rr(uint64_t n) { return n ? rnd() % n : 0; }

static void fill(mp_limb_t *x, size_t n, int kind, int c) {
  for (size_t i = 0; i < n; i++) x[i] = rnd();
  switch (kind) {
    case 1: for (size_t i = 0; i < n; i++) x[i] = ~0ull; break;                                  // all ones
    case 2: for (size_t i = 0; i < n; i++) if ((i / c) % 2 == 1) x[i] = 0; break;               // zero chunks
    case 3: for (size_t i = 0; i < n; i++) if ((i / c) % 3 != 0) x[i] = ~0ull; break;            // ones chunks
    case 4: memset(x, 0, n * 8); for (int k = 0; k < 3; k++) x[rr(n)] |= 1ull << rr(64); break;   // sparse
    case 5: for (size_t i = 0; i < n; i++) x[i] = (i % c == (size_t)c - 1) ? ~0ull : (i % c == 0 ? 0 : rnd()); break;
    default: break;
  }
  if (n) { if (!x[n - 1]) x[n - 1] = 1 + rr(3); if (kind == 6) x[n - 1] = 1; }                    // full length
}
static size_t maxn(int S, int c, uint64_t K) {         // largest input length that fits S stages
  size_t lo = 0, hi = (size_t)S * c + 2;
  while (lo < hi) { size_t m = (lo + hi + 1) / 2; if (pipe_stages_needed(c, m, K) <= S) lo = m; else hi = m - 1; }
  return lo;
}

int main(int argc, char **argv) {
  int pf = 0, kern = 1, S = 4, c = 4, mode = 1, local0 = 1, cpu0 = -1; int msg = 0; int early = 0, fF = 0, fG = 1, fF2 = 0, fG2 = 1; uint64_t kmax = 64; long cases = 200, plain_every = 10;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-S")) S = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-c")) c = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-m")) mode = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-K")) kmax = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-n")) cases = atol(argv[++i]);
    else if (!strcmp(argv[i], "-s")) R ^= strtoull(argv[++i], 0, 10) * 0x9e3779b97f4a7c15ull;
    else if (!strcmp(argv[i], "-p")) plain_every = atol(argv[++i]);
    else if (!strcmp(argv[i], "-l")) local0 = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-k")) kern = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-pf")) pf = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-e")) early = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-msg")) msg = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-fold")) { fF = atoi(argv[++i]); fG = atoi(argv[++i]); fF2 = atoi(argv[++i]); fG2 = atoi(argv[++i]); }
    else if (!strcmp(argv[i], "-cpu")) cpu0 = atoi(argv[++i]);
    else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
  }
  int cpus[1024];
  for (int j = 0; j < S - 1; j++) cpus[j] = cpu0 + 1 + j;
  if (cpu0 >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(cpu0, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  pipe_t *p = pipe_new_fold(S, c, mode, cpu0 >= 0 ? cpus : 0, fF ? fF : 1 << 30, fG, fF2, fG2);
  pipe_set_local0(p, local0); pipe_set_kernel(p, kern); pipe_set_prefetch(p, pf); pipe_set_early(p, early); pipe_set_msg(p, msg);
  size_t cap = (size_t)S * c + 64;
  mp_limb_t *x = malloc(cap * 8), *y = malloc(cap * 8), *z = malloc(cap * 8);
  mpz_t ref, got, pl; mpz_inits(ref, got, pl, NULL);
  long fails = 0, nodes = 0, plains = 0, nofit = 0;
  struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  uint64_t kfit = kmax / c * c;                       // largest K that a 1-limb input fits
  while (kfit > (uint64_t)c && !maxn(S, c, kfit)) kfit -= c;
  long hist[4] = {0};
  for (long cs = 0; cs < cases; cs++) {
    // a chain of 1-4 nodes, sized so that the whole chain fits (each node's output is at most a limb longer than
    // the single-node bound), then an input length from short to the capacity
    int chain = 1 + (int)rr(4);
    uint64_t Ks[4], Ktot = 0;
    for (int k = 0; k < chain; k++) { Ks[k] = c * (1 + rr(kfit / c)); Ktot += Ks[k]; }
    size_t mx = maxn(S, c, Ktot);
    while (mx <= (size_t)chain) { if (chain > 1) chain--; else Ks[0] = c * (1 + rr(Ks[0] / c)); Ktot = 0; for (int k = 0; k < chain; k++) Ktot += Ks[k]; mx = maxn(S, c, Ktot); if (chain == 1 && mx) break; }
    if (mx > (size_t)chain) mx -= chain - 1;
    uint64_t K = Ks[0];
    int kind = (int)rr(8);
    size_t n;
    switch (rr(6)) { case 0: n = 1 + rr((size_t)c + 1 < mx ? (size_t)c + 1 : mx); break; case 1: n = mx; break; case 2: n = mx > 2 ? mx - rr(3) : mx; break;
                     default: n = 1 + rr(mx); }
    if (n > mx) n = mx;
    if (!n) n = 1;
    hist[n == mx ? 3 : n <= (size_t)c ? 0 : n * 2 < mx ? 1 : 2]++;
    fill(x, n, kind, c);
    mpz_import(ref, n, -1, 8, 0, 0, x);
    int do_plain = plain_every && cs % plain_every == 0;
    if (do_plain) mpz_set(pl, ref);
    size_t xn = n; uint64_t steps = 0; int ok = 1;
    for (int k = 0; k < chain; k++) {
      uint64_t Kk = Ks[k];
      size_t oc = pipe_outcap(p, xn, Kk);
      if (!oc) { nofit++; break; }                   // grew past the capacity: stop the chain here
      memset(y, 0xA5, cap * 8);
      size_t yn = pipe_A(p, y, x, xn, Kk);
      if (yn == PIPE_NOFIT) { fprintf(stderr, "unexpected NOFIT\n"); return 1; }
      for (size_t i = oc; i < cap; i++) if (y[i] != 0xA5A5A5A5A5A5A5A5ull) { fprintf(stderr, "write past outcap\n"); ok = 0; break; }
      if (yn && !y[yn - 1]) { fprintf(stderr, "not normalized\n"); ok = 0; }
      memcpy(x, y, yn * 8); xn = yn; steps += 64 * Kk; nodes++;
    }
    hk(ref, steps);
    if (do_plain) { plain(pl, steps); plains++; if (mpz_cmp(pl, ref)) { fprintf(stderr, "reference disagrees with plain iteration\n"); return 1; } }
    mpz_import(got, xn, -1, 8, 0, 0, x);
    if (!ok || mpz_cmp(got, ref)) {
      fails++;
      if (fails <= 10) fprintf(stderr, "FAIL case %ld: S=%d c=%d mode=%d K=%lu n=%zu kind=%d chain=%d steps=%lu\n", cs, S, c, mode, (unsigned long)K, n, kind, chain, (unsigned long)steps);
    }
    (void)z;
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  printf("pipetest S=%d c=%d mode=%d early=%d fold=%d/%d/%d/%d local0=%d kmax=%lu: %ld cases (n <= c %ld, short %ld, long %ld, at capacity %ld), %ld nodes, %ld also vs plain iteration, %ld chains cut, %ld failures (%.1f s)\n",
         S, c, mode, early, fF, fG, fF2, fG2, local0, (unsigned long)kfit, cases, hist[0], hist[1], hist[2], hist[3], nodes, plains, nofit, fails, (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9);
  pipe_free(p);
  return fails != 0;
}
