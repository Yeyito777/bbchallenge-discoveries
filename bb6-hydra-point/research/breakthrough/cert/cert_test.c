// Tests for libcert.  Build: make test
#define _GNU_SOURCE
#include "cert.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef unsigned __int128 u128;

static uint64_t seed = 88172645463325252ull;
static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

// plain iteration x += x >> 1 on a limb array of capacity cap; returns the new length
static size_t step(uint64_t *x, size_t n, size_t cap) {
  unsigned c = 0;
  for (size_t i = 0; i < n; i++) {
    uint64_t sh = (x[i] >> 1) | (i + 1 < n ? x[i + 1] << 63 : 0);
    u128 t = (u128)x[i] + sh + c; x[i] = (uint64_t)t; c = (unsigned)(t >> 64);
  }
  if (c) { if (n >= cap) { printf("step overflow\n"); exit(1); } x[n++] = c; }
  return n;
}

// "engine": plain iteration of nsteps (a multiple of 64) from x0, logging leaves of random size.
// flip_leaf >= 0: flip one bit in that logged leaf only (the run itself is right).
// corrupt_at >= 0: flip a state bit at that step and carry on consistently.
static size_t run(cert_t *c, uint64_t x0, uint64_t nsteps, uint64_t *x, size_t cap, long flip_leaf, long corrupt_at, int maxK) {
  size_t n = 1; memset(x, 0, cap * 8); x[0] = x0;
  uint64_t t = 0; long leaf = 0;
  while (t < nsteps) {
    uint32_t K = 1 + rnd() % maxK;
    if (t + 64ull * K > nsteps) K = (uint32_t)((nsteps - t) / 64);
    uint64_t in[CERT_MAXK]; size_t m = n < K ? n : K;
    memcpy(in, x, m * 8);
    if (leaf == flip_leaf) { if (!m) { in[0] = 0; m = 1; } in[rnd() % m] ^= 1ull << (rnd() % 64); }
    cert_leaf(c, in, m, K);
    for (uint64_t i = 0; i < 64ull * K; i++, t++) {
      if ((long)t == corrupt_at) x[0] ^= 1ull << 5;
      n = step(x, n, cap);
    }
    leaf++;
  }
  return n;
}

int main(void) {
  uint64_t primes[CERT_NP];
  cert_random_primes(primes);
  printf("primes %llu %llu %llu %llu\n", (unsigned long long)primes[0], (unsigned long long)primes[1], (unsigned long long)primes[2], (unsigned long long)primes[3]);
  for (int k = 0; k < CERT_NP; k++) CHECK(cert_is_prime(primes[k]) && primes[k] >> 60 == 1, "prime %d", k);
  CHECK(cert_is_prime(2305843009213693951ull) && !cert_is_prime(2305843009213693953ull) && !cert_is_prime(3215031751ull), "Miller-Rabin");

  // 1. the leaf against bit-by-bit iteration, every K and short inputs
  { uint64_t in[CERT_MAXK], a[2 * CERT_MAXK + 4], b[2 * CERT_MAXK + 8]; long cases = 0;
    for (uint32_t K = 1; K <= CERT_MAXK; K++) for (int rep = 0; rep < (K <= 16 ? 40 : 6); rep++) {
      size_t n = rep % 5 == 0 ? rnd() % (K + 1) : K;
      for (size_t i = 0; i < K; i++) in[i] = i < n ? rnd() : 0;
      if (rep == 1) for (size_t i = 0; i < K; i++) in[i] = ~0ull;
      if (rep == 2) for (size_t i = 0; i < K; i++) in[i] = 0;
      size_t la = cert_leaf_eval(in, n, K, a);
      memset(b, 0, sizeof b); memcpy(b, in, K * 8); size_t lb = K;
      for (uint32_t s = 0; s < 64 * K; s++) lb = step(b, lb, 2 * CERT_MAXK + 8);
      while (lb && !b[lb - 1]) lb--;
      CHECK(la == lb && !memcmp(a, b, la * 8), "leaf K=%u rep=%d", K, rep); cases++;
    }
    printf("leaf: %ld cases against plain iteration\n", cases); }

  // 2. whole runs, faults, joins, thread counts
  size_t cap = 4096; uint64_t *x = malloc(cap * 8), *y = malloc(cap * 8);
  uint64_t rin[CERT_NP], rout[CERT_NP], x0 = 10;
  for (int th = 1; th <= 4; th += 3) {
    cert_t *c = cert_new(primes, th, 0);
    cert_resid(c, &x0, 1, rin);
    for (int rep = 0; rep < 6; rep++) {
      uint64_t nsteps = 64 * (1 + rnd() % 2000); int maxK = rep % 2 ? 16 : CERT_MAXK;
      uint64_t s0 = seed; cert_sum_t s;
      size_t n = run(c, x0, nsteps, x, cap, -1, -1, maxK); cert_take(c, &s); cert_resid(c, x, n, rout);
      CHECK(s.steps == nsteps && cert_check(c, rin, rout, &s), "true run rejected (th %d rep %d)", th, rep);
      x[n / 2] ^= 1ull << 17; cert_resid(c, x, n, rout);
      CHECK(!cert_check(c, rin, rout, &s), "wrong final number accepted");
      seed = s0; n = run(c, x0, nsteps, x, cap, (long)(rnd() % 3), -1, maxK); cert_take(c, &s); cert_resid(c, x, n, rout);
      CHECK(!cert_check(c, rin, rout, &s), "flipped log bit accepted");
      seed = s0; n = run(c, x0, nsteps, x, cap, -1, (long)(rnd() % nsteps), maxK); cert_take(c, &s); cert_resid(c, x, n, rout);
      CHECK(!cert_check(c, rin, rout, &s), "mid-run corruption accepted");
      // the same run cut into three blocks, sums joined; and a segment certified from its own start
      seed = s0; uint64_t a = 64 * (rnd() % (nsteps / 64 + 1)), b = a + 64 * (rnd() % ((nsteps - a) / 64 + 1));
      cert_sum_t s1, s2, s3, s12, s123; uint64_t rmid[CERT_NP];
      size_t n1 = run(c, x0, a, x, cap, -1, -1, 16); cert_take(c, &s1);
      memcpy(y, x, cap * 8); cert_resid(c, x, n1, rmid);
      // continue from y: emulate by re-running the tail with y as a multi-limb start
      size_t ny = n1; uint64_t t = a;
      while (t < nsteps) {
        if (t == b) cert_take(c, &s2);
        uint32_t K = 1 + rnd() % 16; if (t < b && t + 64ull * K > b) K = (uint32_t)((b - t) / 64); if (t + 64ull * K > nsteps) K = (uint32_t)((nsteps - t) / 64);
        cert_leaf(c, y, ny < K ? ny : K, K);
        for (uint64_t i = 0; i < 64ull * K; i++, t++) ny = step(y, ny, cap);
      }
      if (b == nsteps) cert_take(c, &s2);
      cert_take(c, &s3); if (b == nsteps) cert_zero(&s3);
      cert_join(c, &s1, &s2, &s12); cert_join(c, &s12, &s3, &s123); cert_resid(c, y, ny, rout);
      CHECK(s123.steps == nsteps && cert_check(c, rin, rout, &s123), "joined sums rejected (a=%llu b=%llu n=%llu)", (unsigned long long)a, (unsigned long long)b, (unsigned long long)nsteps);
      cert_sum_t s23; cert_join(c, &s2, &s3, &s23);
      CHECK(cert_check(c, rmid, rout, &s23), "segment from its own start rejected");
      if (s1.steps) CHECK(!cert_check(c, rin, rout, &s23), "segment sum accepted for the wrong start");
    }
    cert_free(c);
  }
  // 3. residues: pieces joined = whole; against a slow reference
  { cert_t *c = cert_new(primes, 1, 0); size_t n = 1000; for (size_t i = 0; i < n; i++) x[i] = rnd();
    uint64_t whole[CERT_NP], lo[CERT_NP], hi[CERT_NP], j[CERT_NP];
    cert_resid(c, x, n, whole);
    for (int k = 0; k < CERT_NP; k++) { uint64_t r = 0; for (size_t i = n; i-- > 0;) r = (uint64_t)((((u128)r << 64) | x[i]) % primes[k]); CHECK(r == whole[k], "resid prime %d", k); }
    for (size_t cut = 0; cut <= n; cut += 137) { cert_resid(c, x, cut, lo); cert_resid(c, x + cut, n - cut, hi); cert_resid_join(c, lo, cut, hi, j); CHECK(!memcmp(j, whole, sizeof j), "resid join at %zu", cut); }
    cert_free(c); }
  // 3b. the first N mod 64 steps: H^33(10) = 6153400 (the hydra point's start, also proved in rocq/Certificate.v)
  { cert_t *c = cert_new(primes, 1, 0); uint64_t v[2], r[CERT_NP], rr[CERT_NP];
    CHECK(cert_start(c, 10, 33, v, r) && v[0] == 6153400 && v[1] == 0, "H^33(10)");
    cert_resid(c, v, 1, rr); CHECK(!memcmp(r, rr, sizeof r), "start residues");
    CHECK(cert_start(c, ~0ull, 63, v, r), "start, largest"); u128 w = ~0ull; for (int i = 0; i < 63; i++) w += w >> 1;
    CHECK(v[0] == (uint64_t)w && v[1] == (uint64_t)(w >> 64) && !cert_start(c, 10, 64, v, r), "start bounds");
    cert_free(c); }
  // 3c. the chain-side cost in steady state: the chain does ~0.5 us of other work per leaf (as in a run), so the
  //     3 checker threads keep up and the chunks come back from their caches; only the hook itself is timed
  { cert_t *c = cert_new(primes, 3, 0); static uint64_t tab[64][16]; long nl = 3000000; cert_sum_t s; uint64_t st;
    for (int i = 0; i < 64; i++) for (int k = 0; k < 16; k++) tab[i][k] = rnd();
    uint64_t cyc = 0, junk = 1; double t0 = now(); uint64_t c0 = __builtin_ia32_rdtsc();
    for (long i = 0; i < nl; i++) {
      for (int k = 0; k < 260; k++) { junk ^= junk << 13; junk ^= junk >> 7; junk ^= junk << 17; }
      uint64_t a = __builtin_ia32_rdtsc(); cert_leaf(c, tab[(i + junk) & 63], 16, 16); cyc += __builtin_ia32_rdtsc() - a;
    }
    double t1 = now(); uint64_t c1 = __builtin_ia32_rdtsc(); cert_take(c, &s); cert_stats(c, 0, &st);
    printf("hook: %.1f ns per 16-limb leaf in steady state (leaf period %.0f ns, chain waited %llu times)\n",
           (double)cyc / (c1 - c0) * (t1 - t0) / nl * 1e9, (t1 - t0) / nl * 1e9, (unsigned long long)st);
    cert_free(c); }
  // 4. speed: 16-limb leaves (1024 steps), one checker thread
  { cert_t *c = cert_new(primes, 1, 0); uint64_t in[16]; long nl = 400000; double t0 = now(); cert_sum_t s;
    for (long i = 0; i < nl; i++) { for (int k = 0; k < 16; k++) in[k] = rnd(); cert_leaf(c, in, 16, 16); }
    double t1 = now(); cert_take(c, &s); double t2 = now();
    printf("speed: chain side %.0f ns per leaf; one checker thread %.0f ns per 1024-step leaf (%.2f ns/step) -> %.0f core-hours for the full run\n",
           (t1 - t0) / nl * 1e9, (t2 - t0) / nl * 1e9, (t2 - t0) / nl * 1e9 / 1024, 114817814715809.0 / 1024 * (t2 - t0) / nl / 3600);
    cert_free(c); }
  printf(fails ? "%d FAILURES\n" : "all tests passed\n", fails);
  return fails != 0;
}
