// libcert implementation.  See cert.h.  Plain C11 + pthreads, no other dependencies.
#define _GNU_SOURCE
#include "cert.h"
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned __int128 u128;

#define CERT_CHUNK_BYTES (1u << 20)     // leaf records per chunk, in bytes of buffer
#define CERT_QUEUE 256                  // chunks that may wait for a checker before the chain blocks
#define MAXL (2 * CERT_MAXK + 4)        // limbs of a leaf output

// ---------------------------------------------------------------- arithmetic mod p (p < 2^61)
static inline uint64_t mulmod(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((u128)a * b % p); }
static inline uint64_t addmod(uint64_t a, uint64_t b, uint64_t p) { uint64_t s = a + b; return s >= p ? s - p : s; }
static inline uint64_t submod(uint64_t a, uint64_t b, uint64_t p) { return a >= b ? a - b : a + p - b; }
static uint64_t powmod(uint64_t b, uint64_t e, uint64_t p) {
  uint64_t r = 1 % p; b %= p;
  while (e) { if (e & 1) r = mulmod(r, b, p); b = mulmod(b, b, p); e >>= 1; }
  return r;
}

int cert_is_prime(uint64_t n) {
  static const uint64_t B[12] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};   // enough for all n < 2^64
  if (n < 2) return 0;
  for (int i = 0; i < 12; i++) { if (n == B[i]) return 1; if (n % B[i] == 0) return 0; }
  uint64_t d = n - 1; int s = 0;
  while (!(d & 1)) { d >>= 1; s++; }
  for (int i = 0; i < 12; i++) {
    uint64_t y = powmod(B[i], d, n);
    if (y == 1 || y == n - 1) continue;
    int comp = 1;
    for (int r = 1; r < s; r++) { y = mulmod(y, y, n); if (y == n - 1) { comp = 0; break; } }
    if (comp) return 0;
  }
  return 1;
}

void cert_random_primes(uint64_t primes[CERT_NP]) {
  FILE *f = fopen("/dev/urandom", "rb");
  if (!f) { perror("cert: /dev/urandom"); exit(2); }
  for (int k = 0; k < CERT_NP;) {
    uint64_t v;
    if (fread(&v, 8, 1, f) != 1) { perror("cert: read urandom"); exit(2); }
    v = (v >> 4) | (1ull << 60) | 1;                       // odd, in [2^60, 2^61)
    if (!cert_is_prime(v)) continue;
    int dup = 0; for (int j = 0; j < k; j++) dup |= primes[j] == v;
    if (!dup) primes[k++] = v;
  }
  fclose(f);
}

// ---------------------------------------------------------------- the leaf, recomputed independently
static uint16_t T8[256];                 // H^8(r), r < 256  (< 2^13)
static const uint64_t P3_8 = 6561, P3_32 = 1853020188851841ull;     // 3^8, 3^32
static pthread_once_t T8_once = PTHREAD_ONCE_INIT;
static void t8_init(void) { for (unsigned r = 0; r < 256; r++) { unsigned t = r; for (int i = 0; i < 8; i++) t += t >> 1; T8[r] = (uint16_t)t; } }

// out = H^(64K)(in), by 2K passes of 32 steps:  x = (x >> 32) * 3^32 + H^32(x mod 2^32)
size_t cert_leaf_eval(const uint64_t *in, size_t n, uint32_t K, uint64_t *x) {
  pthread_once(&T8_once, t8_init);
  size_t cap = 2 * (size_t)K + 4, len = K;
  memset(x, 0, cap * 8);
  memcpy(x, in, (n < K ? n : K) * 8);
  for (uint32_t pass = 0; pass < 2 * K; pass++) {
    uint64_t h = x[0] & 0xffffffffu;
    for (int i = 0; i < 4; i++) h = (h >> 8) * P3_8 + T8[h & 255];        // H^32 of a 32-bit value, < 2^51
    u128 carry = h;
    size_t m = len + 1 < cap ? len + 1 : cap;
    for (size_t i = 0; i < m; i++) {
      uint64_t s = (x[i] >> 32) | (i + 1 < cap ? x[i + 1] << 32 : 0);
      carry += (u128)s * P3_32;
      x[i] = (uint64_t)carry; carry >>= 64;
    }
    if (carry) { fprintf(stderr, "cert: leaf overflow\n"); abort(); }
    len = m; while (len && !x[len - 1]) len--;
  }
  return len;
}

// ---------------------------------------------------------------- the library
typedef struct chunk { struct chunk *next; uint64_t t0; size_t used, nleaf; uint64_t buf[CERT_CHUNK_BYTES / 8]; } chunk_t;

struct cert {
  uint64_t p[CERT_NP], c23[CERT_NP];             // c23 = 2/3 mod p
  uint64_t w[CERT_NP][MAXL + 1];                 // 2^(64 i) mod p
  uint64_t ck[CERT_NP][CERT_MAXK + 1];           // (2/3)^(64 K) mod p
  int nth; pthread_t *th;
  pthread_mutex_t mu; pthread_cond_t cv_work, cv_done, cv_space;
  chunk_t *qhead, *qtail, *freel; int queued, inflight, stop;
  chunk_t *cur; uint64_t t;                      // producer state: open chunk, steps since last take
  uint64_t acc[CERT_NP];                         // sum of finished chunks since last take
  uint64_t leaves, stalls;
};

static uint64_t resid_small(const cert_t *c, int k, const uint64_t *x, size_t n) {   // n <= MAXL
  u128 lo = 0, hi = 0;
  for (size_t i = 0; i < n; i++) { u128 pr = (u128)x[i] * c->w[k][i]; lo += (uint64_t)pr; hi += (uint64_t)(pr >> 64); }
  uint64_t p = c->p[k];
  return addmod((uint64_t)(lo % p), mulmod((uint64_t)(hi % p), c->w[k][1], p), p);
}

static void process(cert_t *c, chunk_t *ch, uint64_t sum[CERT_NP]) {
  uint64_t g[CERT_NP], a[CERT_NP] = {0}, out[MAXL];
  for (int k = 0; k < CERT_NP; k++) g[k] = 1;
  size_t pos = 0;
  for (size_t j = 0; j < ch->nleaf; j++) {
    uint32_t K = (uint32_t)ch->buf[pos], n = (uint32_t)(ch->buf[pos] >> 32);
    const uint64_t *R = ch->buf + pos + 1;
    size_t on = cert_leaf_eval(R, n, K, out);
    for (int k = 0; k < CERT_NP; k++) {
      uint64_t p = c->p[k], g2 = mulmod(g[k], c->ck[k][K], p);
      a[k] = addmod(a[k], mulmod(resid_small(c, k, R, n), g[k], p), p);
      a[k] = submod(a[k], mulmod(resid_small(c, k, out, on), g2, p), p);
      g[k] = g2;
    }
    pos += 1 + n;
  }
  for (int k = 0; k < CERT_NP; k++) sum[k] = mulmod(a[k], powmod(c->c23[k], ch->t0, c->p[k]), c->p[k]);
}

static void *worker(void *v) {
  cert_t *c = v;
  pthread_mutex_lock(&c->mu);
  for (;;) {
    while (!c->qhead && !c->stop) pthread_cond_wait(&c->cv_work, &c->mu);
    if (!c->qhead && c->stop) break;
    chunk_t *ch = c->qhead; c->qhead = ch->next; if (!c->qhead) c->qtail = 0;
    c->queued--; c->inflight++;
    pthread_cond_signal(&c->cv_space);
    pthread_mutex_unlock(&c->mu);
    uint64_t sum[CERT_NP];
    process(c, ch, sum);
    pthread_mutex_lock(&c->mu);
    for (int k = 0; k < CERT_NP; k++) c->acc[k] = addmod(c->acc[k], sum[k], c->p[k]);
    ch->next = c->freel; c->freel = ch;
    c->inflight--;
    if (!c->queued && !c->inflight) pthread_cond_broadcast(&c->cv_done);
  }
  pthread_mutex_unlock(&c->mu);
  return 0;
}

cert_t *cert_new(const uint64_t primes[CERT_NP], int nthreads, const int *cpus) {
  pthread_once(&T8_once, t8_init);
  cert_t *c = calloc(1, sizeof *c);
  if (!c) { perror("cert: calloc"); exit(2); }
  for (int k = 0; k < CERT_NP; k++) {
    uint64_t p = primes[k];
    if (p < (1ull << 60) || p >= (1ull << 61) || !cert_is_prime(p)) { fprintf(stderr, "cert: bad prime %llu\n", (unsigned long long)p); exit(2); }
    for (int j = 0; j < k; j++) if (primes[j] == p) { fprintf(stderr, "cert: repeated prime\n"); exit(2); }
    c->p[k] = p;
    c->c23[k] = mulmod(2, powmod(3, p - 2, p), p);
    c->w[k][0] = 1; uint64_t w1 = (uint64_t)(((u128)1 << 64) % p);
    for (int i = 1; i <= MAXL; i++) c->w[k][i] = mulmod(c->w[k][i - 1], w1, p);
    for (int K = 0; K <= CERT_MAXK; K++) c->ck[k][K] = powmod(c->c23[k], 64ull * K, p);
  }
  pthread_mutex_init(&c->mu, 0); pthread_cond_init(&c->cv_work, 0); pthread_cond_init(&c->cv_done, 0); pthread_cond_init(&c->cv_space, 0);
  c->nth = nthreads < 1 ? 1 : nthreads;
  c->th = calloc(c->nth, sizeof *c->th);
  for (int i = 0; i < c->nth; i++) {
    pthread_create(&c->th[i], 0, worker, c);
    if (cpus) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpus[i], &s); pthread_setaffinity_np(c->th[i], sizeof s, &s); }
  }
  return c;
}

void cert_free(cert_t *c) {
  pthread_mutex_lock(&c->mu); c->stop = 1; pthread_cond_broadcast(&c->cv_work); pthread_mutex_unlock(&c->mu);
  for (int i = 0; i < c->nth; i++) pthread_join(c->th[i], 0);
  for (chunk_t *x = c->freel; x;) { chunk_t *n = x->next; free(x); x = n; }
  free(c->cur); free(c->th); free(c);
}

static void submit(cert_t *c) {                    // hand the open chunk to the checkers
  chunk_t *ch = c->cur; c->cur = 0;
  if (!ch) return;
  if (!ch->nleaf) { c->cur = ch; return; }
  pthread_mutex_lock(&c->mu);
  if (c->queued >= CERT_QUEUE) { c->stalls++; while (c->queued >= CERT_QUEUE) pthread_cond_wait(&c->cv_space, &c->mu); }
  ch->next = 0; if (c->qtail) c->qtail->next = ch; else c->qhead = ch; c->qtail = ch; c->queued++;
  pthread_cond_signal(&c->cv_work);
  pthread_mutex_unlock(&c->mu);
}

void cert_leaf(cert_t *c, const uint64_t *in, size_t n, uint32_t K) {
  if (!K || K > CERT_MAXK) { fprintf(stderr, "cert: leaf of %u limbs (max %d)\n", K, CERT_MAXK); abort(); }
  if (n > K) n = K;
  while (n && !in[n - 1]) n--;
  chunk_t *ch = c->cur;
  if (ch && ch->used + 1 + n > sizeof ch->buf / 8) { submit(c); ch = c->cur; }   // full: submit clears c->cur
  if (!ch) {
    pthread_mutex_lock(&c->mu); ch = c->freel; if (ch) c->freel = ch->next; pthread_mutex_unlock(&c->mu);
    if (!ch) { ch = malloc(sizeof *ch); if (!ch) { perror("cert: malloc"); exit(2); } }
    ch->used = 0; ch->nleaf = 0; ch->next = 0; c->cur = ch;
  }
  if (!ch->nleaf) ch->t0 = c->t;                    // first leaf of this chunk: its offset in the block
  ch->buf[ch->used] = (uint64_t)K | ((uint64_t)n << 32);
  memcpy(ch->buf + ch->used + 1, in, n * 8);
  ch->used += 1 + n; ch->nleaf++;
  c->t += 64ull * K; c->leaves++;
}

void cert_take(cert_t *c, cert_sum_t *out) {
  submit(c);
  pthread_mutex_lock(&c->mu);
  while (c->queued || c->inflight) pthread_cond_wait(&c->cv_done, &c->mu);
  for (int k = 0; k < CERT_NP; k++) { out->a[k] = c->acc[k]; c->acc[k] = 0; }
  pthread_mutex_unlock(&c->mu);
  out->steps = c->t; c->t = 0;
}

void cert_zero(cert_sum_t *s) { memset(s, 0, sizeof *s); }

void cert_join(const cert_t *c, const cert_sum_t *l, const cert_sum_t *r, cert_sum_t *out) {
  cert_sum_t o;
  for (int k = 0; k < CERT_NP; k++)
    o.a[k] = addmod(l->a[k], mulmod(r->a[k], powmod(c->c23[k], l->steps, c->p[k]), c->p[k]), c->p[k]);
  o.steps = l->steps + r->steps;
  *out = o;
}

void cert_resid(const cert_t *c, const uint64_t *x, size_t n, uint64_t r[CERT_NP]) {
  for (int k = 0; k < CERT_NP; k++) {
    uint64_t p = c->p[k], acc = 0, wb = c->w[k][MAXL];
    size_t top = n % MAXL ? n - n % MAXL : (n ? n - MAXL : 0);
    for (size_t i = top;; i -= MAXL) {              // Horner over blocks of MAXL limbs, highest first
      size_t len = n - i < MAXL ? n - i : MAXL;
      acc = addmod(mulmod(acc, wb, p), resid_small(c, k, x + i, len), p);
      if (!i) break;
    }
    r[k] = n ? acc : 0;
  }
}

void cert_resid_join(const cert_t *c, const uint64_t lo[CERT_NP], uint64_t lo_limbs, const uint64_t hi[CERT_NP], uint64_t out[CERT_NP]) {
  for (int k = 0; k < CERT_NP; k++) {
    uint64_t p = c->p[k], sh = powmod(c->w[k][1], lo_limbs, p);
    out[k] = addmod(lo[k] % p, mulmod(hi[k] % p, sh, p), p);
  }
}

int cert_start(const cert_t *c, uint64_t x, unsigned rem, uint64_t value[2], uint64_t r[CERT_NP]) {
  if (rem >= 64) return 0;
  u128 v = x;                                        // v < 2^64 * 1.5^63 < 2^101: no overflow
  for (unsigned i = 0; i < rem; i++) v += v >> 1;
  value[0] = (uint64_t)v; value[1] = (uint64_t)(v >> 64);
  cert_resid(c, value, value[1] ? 2 : (value[0] ? 1 : 0), r);
  return 1;
}

int cert_check(const cert_t *c, const uint64_t in[CERT_NP], const uint64_t out[CERT_NP], const cert_sum_t *s) {
  int ok = 1;
  for (int k = 0; k < CERT_NP; k++) {
    uint64_t p = c->p[k];
    uint64_t rhs = addmod(s->a[k], mulmod(out[k] % p, powmod(c->c23[k], s->steps, p), p), p);
    ok &= rhs == in[k] % p;
  }
  return ok;
}

void cert_stats(const cert_t *c, uint64_t *leaves, uint64_t *stalls) { if (leaves) *leaves = c->leaves; if (stalls) *stalls = c->stalls; }
const uint64_t *cert_primes(const cert_t *c) { return c->p; }
