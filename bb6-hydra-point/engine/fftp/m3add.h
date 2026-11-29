// fftp/m3add.h (PIPE lane, M3): an add of a product into a node's output, low mp_limb_ts first, with published progress, so
// readers and later adds into the same buffer can follow it block by block instead of waiting for the whole add.
#ifndef M3ADD_H
#define M3ADD_H
#include <gmp.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#ifndef M3_RELAX
#if defined(__x86_64__)
#include <immintrin.h>
#define M3_RELAX() _mm_pause()
#else
#define M3_RELAX() __asm__ volatile("yield" ::: "memory")
#endif
#endif
#ifndef M3_STRESS
#define M3_STRESS() ((void)0)
#endif
// M3 progress record of one add: mp_limb_ts [0, prog) of its destination are final with respect to this add and every add
// before it into the same buffer; seq identifies the job (records are reused every other job; a stale seq reads as done)
static inline size_t m3_norm(const mp_limb_t *x, size_t n) { while (n && !x[n - 1]) n--; return n; }
// bell, waiters: threads that stopped spinning sleep on bell; the adder rings it after a publish when waiters > 0
typedef struct pend_s { _Atomic uint64_t prog; _Atomic int done; _Atomic uint64_t seq; size_t ub, len; _Atomic int bell, waiters; char pad[56]; } pend_t;
static inline int pend_over(const pend_t *p, uint64_t seq) {   // the add is finished (or the record went to a later job)
  return atomic_load_explicit(&p->seq, memory_order_acquire) != seq || atomic_load_explicit(&p->done, memory_order_acquire);
}
static inline int pend_ok(const pend_t *p, uint64_t seq, size_t need) { return pend_over(p, seq) || atomic_load(&p->prog) >= need; }
// wait until mp_limb_ts [0, need) of the add's destination are final. pend_spin only spins (the main thread, which owns its
// core); pend_wait spins a little, then sleeps on the record's bell (100 us timeout as the backstop). No sched_yield
// loops: dozens of threads yielding in a loop slowed the team products by 20-30% (sessions 7 and 10).
static inline void pend_spin(const pend_t *p, uint64_t seq, size_t need) {
  if (!p) return;
  while (!pend_ok(p, seq, need)) M3_RELAX();
}
static inline void pend_wait(const pend_t *p, uint64_t seq, size_t need) {
  if (!p) return;
  for (int i = 0; i < 4096; i++) { if (pend_ok(p, seq, need)) return; M3_RELAX(); }
  pend_t *q = (pend_t *)p;
  for (;;) {
    int v = atomic_load(&q->bell);
    atomic_fetch_add(&q->waiters, 1);
    if (pend_ok(p, seq, need)) { atomic_fetch_sub(&q->waiters, 1); return; }
    struct timespec ts = {0, 100000};
    syscall(SYS_futex, &q->bell, FUTEX_WAIT_PRIVATE, v, &ts, NULL, 0);
    atomic_fetch_sub(&q->waiters, 1);
  }
}
static inline void pend_ring(pend_t *me) {        // after a publish (seq_cst on both sides: a sleeper is never missed)
  if (atomic_load(&me->waiters)) { atomic_fetch_add(&me->bell, 1); syscall(SYS_futex, &me->bell, FUTEX_WAKE_PRIVATE, 1 << 30, NULL, NULL, 0); }
}
// x[0..U) = x[0..xn) + y[0..yn) in blocks, low mp_limb_ts first, behind the add before it (prev); x mp_limb_ts at or above xn read
// as 0; every mp_limb_t below U is written (zeros above the sum), so a length bound never exposes stale mp_limb_ts. Progress is
// published per block after the block's carry-out is known. We stay a cache line behind prev: a block starts once prev has
// passed its end, plus 8 limbs when that end is not on a cache-line boundary (so two adders never write the same line).
// m3_add_part does the blocks starting in [lo0, hi0) only (lo0 a multiple of M3BLK), carry in and out through *cyp, and
// finishes the record when it reaches U: one add can be split between two threads (-M3 4: main does the low block).
#define M3BLK 512
static inline size_t m3_need(const mp_limb_t *x, size_t hi) { return hi + (((uintptr_t)(x + hi) & 63) ? 8 : 0); }
static void m3_add_part(mp_limb_t *x, size_t xn, const mp_limb_t *y, size_t yn, size_t U, const pend_t *prev, uint64_t pseq,
                        pend_t *me, size_t lo0, size_t hi0, mp_limb_t *cyp, int nap) {
  if (U < (xn > yn ? xn : yn) + 1) { fprintf(stderr, "M3: add bound %zu below %zu\n", U, (xn > yn ? xn : yn) + 1); exit(1); }
  if (lo0 >= U) return;
  mp_limb_t cy = *cyp;
  size_t lo = lo0, end = hi0 < U ? hi0 : U;
  for (; lo < end; lo += M3BLK) {
    size_t hi = lo + M3BLK < U ? lo + M3BLK : U;
    if (prev) { if (nap) pend_wait(prev, pseq, m3_need(x, hi)); else pend_spin(prev, pseq, m3_need(x, hi)); }
    size_t a1 = xn < hi ? (xn > lo ? xn : lo) : hi, b1 = yn < hi ? (yn > lo ? yn : lo) : hi;   // x valid in [lo, a1), y in [lo, b1)
    size_t m = a1 < b1 ? a1 : b1, M = a1 > b1 ? a1 : b1;
    if (m > lo) { mp_limb_t c1 = cy ? mpn_add_1(x + lo, x + lo, m - lo, cy) : 0; cy = c1 + mpn_add_n(x + lo, x + lo, y + lo, m - lo); }
    if (M > m) {
      if (a1 > b1) cy = cy ? mpn_add_1(x + m, x + m, M - m, cy) : 0;          // only x
      else { memcpy(x + m, y + m, (M - m) * sizeof(mp_limb_t)); cy = cy ? mpn_add_1(x + m, x + m, M - m, cy) : 0; }   // only y
    }
    if (hi > M) { x[M] = cy; cy = 0; if (hi > M + 1) memset(x + M + 1, 0, (hi - M - 1) * sizeof(mp_limb_t)); }
    M3_STRESS();
    atomic_store(&me->prog, hi);
    pend_ring(me);
  }
  *cyp = cy;
  if (lo >= U) { me->len = m3_norm(x, U); atomic_store(&me->done, 1); pend_ring(me); }
}
static inline void m3_add(mp_limb_t *x, size_t xn, const mp_limb_t *y, size_t yn, size_t U, const pend_t *prev, uint64_t pseq, pend_t *me) {
  mp_limb_t cy = 0; m3_add_part(x, xn, y, yn, U, prev, pseq, me, 0, SIZE_MAX, &cy, 1);
}
#endif
