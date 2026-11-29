// m3addtest: the M3 add chain (engine-pipe/fftp/m3add.h) under stress. D adder threads add their operands into one
// buffer, each trailing the one before it, with random delays; reader threads wait for the last adder's progress and
// check that every limb below it already has its final value. Operands: all ones, 2^k - 1 ending at block boundaries
// (long carry runs across blocks and across adders), sparse and random. Half the trials use a cache-line aligned buffer
// (no extra margin between adders); half split every add as -M3 4 does: the test's main thread adds the first block of
// each operand in order, then the adder thread does the rest with the carry.
//   m3addtest [trials] [max adders]
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <time.h>
static __thread uint64_t ST;
static void stress_delay(void) {
  if (!ST) ST = (uint64_t)(uintptr_t)&ST ^ (uint64_t)clock();
  ST ^= ST << 13; ST ^= ST >> 7; ST ^= ST << 17;
  if ((ST & 7) == 0) sched_yield(); else if ((ST & 3) == 0) { volatile int k = 0; for (int i = 0; i < (int)(ST >> 50); i++) k += i; }
}
#define M3_STRESS() stress_delay()
#include "m3add.h"

#define MAXD 12
typedef struct { mp_limb_t *x; size_t xn, yn, U; mp_limb_t *y; pend_t *prev, *me; uint64_t pseq; size_t lo0; mp_limb_t cy0; } job_t;
static void *adder(void *v) { job_t *j = v; mp_limb_t cy = j->cy0; m3_add_part(j->x, j->xn, j->y, j->yn, j->U, j->prev, j->pseq, j->me, j->lo0, SIZE_MAX, &cy, 1); return 0; }
typedef struct { const mp_limb_t *x, *ref; size_t need; pend_t *last; int bad; } rd_t;
static void *reader(void *v) {
  rd_t *r = v; pend_wait(r->last, 1, r->need);
  for (size_t i = 0; i < r->need; i++) if (r->x[i] != r->ref[i]) { r->bad = 1; break; }
  return 0;
}
static uint64_t R = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { R ^= R << 13; R ^= R >> 7; R ^= R << 17; return R; }
static void fill(mp_limb_t *y, size_t n, int kind) {
  for (size_t i = 0; i < n; i++) {
    switch (kind) {
      case 0: y[i] = ~0ull; break;                                                       // all ones
      case 1: y[i] = (i + 1) % M3BLK < 3 ? ~0ull : rnd(); break;                         // ones across block edges
      case 2: y[i] = i < n - 1 ? ~0ull : 1; break;                                       // 2^(64(n-1)) - 1 + top
      case 3: y[i] = (rnd() & 15) == 0 ? rnd() : 0; break;                               // sparse
      default: y[i] = rnd();
    }
  }
  if (n && !y[n - 1]) y[n - 1] = 1;
}
int main(int argc, char **argv) {
  long trials = argc > 1 ? atol(argv[1]) : 300; int maxd = argc > 2 ? atoi(argv[2]) : 8;
  long bad = 0, checks = 0;
  for (long t = 0; t < trials; t++) {
    int D = 1 + (int)(rnd() % maxd);
    size_t xn = (size_t)(rnd() % (5 * M3BLK)), cap = 8 * M3BLK + 64;
    int al = (int)(rnd() & 1), split = (int)(rnd() & 1);
    mp_limb_t *xraw = al ? aligned_alloc(64, cap * 8) : calloc(cap + 8, 8), *x = al ? xraw : xraw + 1 + rnd() % 7;
    mp_limb_t *ref = calloc(cap, 8), *ys[MAXD];
    for (size_t i = 0; i < cap; i++) x[i] = 0xdeadbeefdeadbeefull;             // stale limbs above every bound
    int k0 = (int)(rnd() % 5); fill(x, xn, k0); memcpy(ref, x, xn * 8); memset(ref + xn, 0, (cap - xn) * 8);
    pend_t me[MAXD]; job_t J[MAXD]; pthread_t th[MAXD], rt[4]; rd_t rd[4];
    size_t bound = xn;
    for (int d = 0; d < D; d++) {
      size_t yn = 1 + (size_t)(rnd() % (6 * M3BLK)); ys[d] = malloc(yn * 8); fill(ys[d], yn, (int)(rnd() % 5));
      mpn_add(ref, ref, cap - 8, ys[d], yn);                                       // the final value
      size_t U = (bound > yn ? bound : yn) + 1 + (size_t)(rnd() % 3);              // sometimes above the minimum
      memset(&me[d], 0, sizeof me[d]); atomic_store(&me[d].seq, 1); me[d].ub = U;
      J[d] = (job_t){x, bound, yn, U, ys[d], d ? &me[d - 1] : 0, &me[d], 1, 0, 0};
      bound = U;
    }
    int nr = 1 + (int)(rnd() % 4);
    for (int i = 0; i < nr; i++) { rd[i] = (rd_t){x, ref, 1 + (size_t)(rnd() % bound), &me[D - 1], 0}; }
    for (int i = 0; i < nr; i++) pthread_create(&rt[i], 0, reader, &rd[i]);
    if (split) for (int d = 0; d < D; d++) {                                         // main: first block of each, in order
      mp_limb_t cy = 0; m3_add_part(x, J[d].xn, J[d].y, J[d].yn, J[d].U, J[d].prev, 1, &me[d], 0, M3BLK, &cy, 0);
      J[d].lo0 = M3BLK; J[d].cy0 = cy; pthread_create(&th[d], 0, adder, &J[d]);
    }
    else for (int d = D - 1; d >= 0; d--) pthread_create(&th[d], 0, adder, &J[d]);   // later adders start first
    for (int d = 0; d < D; d++) pthread_join(th[d], 0);
    for (int i = 0; i < nr; i++) { pthread_join(rt[i], 0); bad += rd[i].bad; checks++; }
    size_t fl = m3_norm(ref, cap - 8);
    if (memcmp(x, ref, bound * 8) || me[D - 1].len != fl) { bad++; fprintf(stderr, "trial %ld: final value wrong (D=%d xn=%zu)\n", t, D, xn); }
    checks++;
    for (int d = 0; d < D; d++) free(ys[d]);
    free(xraw); free(ref);
  }
  printf("m3addtest: %ld trials, %ld checks (final values and readers following the progress), %ld bad\n", trials, checks, bad);
  return bad != 0;
}
