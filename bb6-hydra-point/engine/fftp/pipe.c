// pipe.c: the pipeline bottom (speed/DESIGN.md). See pipe.h for the interface.
//
// The number x = sum_j Y_j B^j, B = 2^(64c), with chunk values Y_j < 4B (c+1 limbs, allowed to exceed B). One
// block of 64c steps, P = 3^(64c) (pn limbs):
//   X_0 = Y_0 mod B, v = Y_0 div B, Z = H^(64c)(X_0) + v P,  Pi_j = Y_j P = Pi_j[0] + Pi_j[1] B + Pi_j[2] B^2
//   Y'_0 = Z[0] + Pi_1[0],  Y'_1 = Z[1] + Pi_1[1] + Pi_2[0],  Y'_i = Pi_(i-1)[2] + Pi_i[1] + Pi_(i+1)[0]
// exactly (plain integer sums, no carry between chunks). Stage j owns Y_j: each block it multiplies, sends piece
// [0] down (to j-1) and piece [2] up (to j+1), and adds what its neighbours sent. Stage 0 (the caller) runs the
// leaf with LOWLEVEL's bottom kernel. Mode 1 splits chunk 1 as Y_1 = R_1 + Z1 (Z1 = Z div B of stage 0's previous
// block): stage 1 sends (R_1 P) mod B early, and stage 0 adds (Z1 P) mod B itself; stage 1 still forms the whole
// product (R_1 + Z1) P for its pieces [1] and [2]. Mode 3 (the lead's variant): stage 1 sends (R_1 P) mod B early (a
// short product), then forms the one full product (R_1 + Z1) P for pieces [1] and [2]; stage 0 adds
// ((Z1 P) mod B + (R_1 P) mod B) mod B, which is ((R_1 + Z1) P) mod B exactly, so the pieces sum to (R_1 + Z1) P.
// early (pipe_set_early): the other stages compute their product column by column and send piece [0] (columns below
// c) before the rest of the product.
//
// Messages: per stage a "down" and an "up" box, 4 slots (block number mod 4), each slot a few cache lines of 7
// data limbs + a sequence word (the global block number). Writer: data, release fence, sequence words. Reader:
// polls every line's sequence word, acquire fence, data. A slot is rewritten only 4 blocks later, after its
// reader has provably consumed it (see LOG.md for the argument).
// Chunk j can be nonzero at block b only if B^j <= x_b < 2^(64n + b E), E = ceil(64c log2 1.5): stages above
// top(b) = (64n + bE - 1) div 64c skip the block, and both neighbours of a message agree on that from n alone.
#define _GNU_SOURCE
#include "pipe.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/prctl.h>
#include "ll_kern2.h"

typedef mp_limb_t limb;
#define MAXC PIPE_MAXC
#define MAXPN 52
#define NSLOT 4
#define DPL 7
#define MAXL 8
#ifdef __AVX512IFMA__
#include "pipe_ifma.h"
#endif

#if defined(__x86_64__)
#include <x86intrin.h>
static inline uint64_t ticks(void) { return __rdtsc(); }
static inline void relax(void) { _mm_pause(); }
#else
static inline uint64_t ticks(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static inline void relax(void) { __asm__ volatile("yield" ::: "memory"); }
#endif

#ifdef PIPE_TSAN      // ThreadSanitizer does not model fences: release/acquire on every sequence word instead
#define SEQ_ST(a, v) atomic_store_explicit(a, v, memory_order_release)
#define SEQ_LD(a) atomic_load_explicit(a, memory_order_acquire)
#define FENCE_REL() ((void)0)
#define FENCE_ACQ() ((void)0)
#elif defined(PIPE_RELST)   // timing variant: release store on every sequence word (STLR), no release fence
#define SEQ_ST(a, v) atomic_store_explicit(a, v, memory_order_release)
#define SEQ_LD(a) atomic_load_explicit(a, memory_order_relaxed)
#define FENCE_REL() ((void)0)
#define FENCE_ACQ() atomic_thread_fence(memory_order_acquire)
#else
#define SEQ_ST(a, v) atomic_store_explicit(a, v, memory_order_relaxed)
#define SEQ_LD(a) atomic_load_explicit(a, memory_order_relaxed)
#define FENCE_REL() atomic_thread_fence(memory_order_release)
#define FENCE_ACQ() atomic_thread_fence(memory_order_acquire)
#endif

#ifdef PIPE_STRESS    // random yields and delays at every hand-off point, to shake out ordering bugs
static __thread uint64_t STR_S;
static void stress(void) {
  if (!STR_S) STR_S = (uint64_t)(uintptr_t)&STR_S ^ ticks() ^ 0x9e3779b97f4a7c15ull;
  STR_S ^= STR_S << 13; STR_S ^= STR_S >> 7; STR_S ^= STR_S << 17;
  unsigned r = (unsigned)(STR_S >> 40);
  if ((r & 63) == 0) sched_yield();
  else if ((r & 7) == 0) { volatile unsigned k = 0; for (unsigned i = 0; i < (r >> 8) % 3000; i++) k += i; }
}
#define STRESS() stress()
#define STRESS_COIN() (stress(), (STR_S >> 33) & 1)   // a random bit: move one unit of a top limb to the carry path
#define relax() sched_yield()      // stress builds may run more stages than cores
#else
#define STRESS() ((void)0)
#define STRESS_COIN() 0
#endif

#ifdef PIPE_NOCHECK
#define CHECK(c, msg) ((void)0)
#else
#define CHECK(c, msg) do { if (__builtin_expect(!(c), 0)) { fprintf(stderr, "pipe: check failed: %s (%s:%d)\n", msg, __FILE__, __LINE__); abort(); } } while (0)
#endif

typedef struct { _Atomic uint64_t seq; limb d[MAXC + MAXPN]; } __attribute__((aligned(128))) line_t;
typedef struct { line_t m[NSLOT][1]; } __attribute__((aligned(128))) box_t;
typedef struct { limb hi; _Atomic uint64_t seq; } __attribute__((aligned(128))) done_t;
// per-stage accounting, always on (one writer each: the stage; ticks): time inside nodes, of it waiting for
// neighbours, stage 0's leaf; spinning between nodes; napping between nodes
typedef struct { _Atomic uint64_t node, wait, leaf, nodes, blocks, idle, nap; } __attribute__((aligned(128))) stat_t;
#define SADD(f, v) atomic_store_explicit(&(f), atomic_load_explicit(&(f), memory_order_relaxed) + (v), memory_order_relaxed)
typedef struct {
  box_t down, up;          // written by this stage: piece [0] for stage j-1, piece [2] for stage j+1
  done_t fin;              // written by this stage: top limb of its final chunk, job number (read by stage j+1)
  done_t done;             // written by this stage: carry out of its final low limbs, job number (read by stage 0)
  stat_t stat;             // this stage only
  pthread_t th; int j, cpu, g1, has_th; struct pipe_s *p;   // g1: a thread leader owns chunks [j, g1) (folded top stages)
} __attribute__((aligned(128))) stage_t;
#define GMAXF 8                  // chunks per folded thread, at most
typedef struct {
  _Atomic uint64_t tag;
  _Atomic uintptr_t in, out;
  _Atomic uint64_t n, nb, g0, quit;
} __attribute__((aligned(64))) job_t;

struct pipe_s {
  int S, c, mode, pn, nu, nld, nlu, nl1b, local0, kern, pf, early;
  pipe_leafhook_t hook; void *hookctx;          // called by stage 0 before every block's leaf (certificate)
  uint64_t fault_job;                           // test hook (env PIPE_FAULT=n): stage 1 corrupts its product in job n
  uint64_t E;                                  // bits of growth per block, upper bound
  limb P[MAXPN];                               // 3^(64c)
  limb P_mul[4][MAXPN + 1];                    // 0, P, 2P, 3P for fast Stage-0 v*P
#ifdef __AVX512IFMA__
  ifma_p_t ifma_p;                             // pre-shifted radix-2^52 P for AVX-512 IFMA pmul/pmullo
#endif
  stage_t *st;
  stage_t s1b;                                  // mode 4 (Stage-1B): multiplies Z1(b-1) * P off Stage 0 and Stage 1
  struct { _Atomic uint64_t w; } __attribute__((aligned(128))) jobw;
  job_t ring[64];
  uint64_t g, jobs;                            // next global block number, last job number (caller only)
  uint64_t idle;                               // ticks of spinning before a stage naps between nodes
  double hz;
};

static inline uint64_t top_of(uint64_t bits0, uint64_t b, uint64_t E, int c) { return (bits0 + b * E - 1) / (64 * (uint64_t)c); }

// ---- messages -----------------------------------------------------------------------------------
// MSGF (pipe_set_msg bit 1): one flag per message, the first line's sequence word, stored after every line's data and
// the release fence; the reader polls that line only, then reads the other lines (their requests go out together).
// MSGT (bit 2): a reader does not touch the next message's lines before 0.9 of the last observed interval has passed
// (an early poll holds the line shared: the writer's store must take it back, then the reader fetches it again).
static int MSGF, MSGT;
#ifdef PIPE_BLOCK_STATS
#define BTICKS() ticks()
#else
#define BTICKS() ((uint64_t)0)
#endif
static inline void put_data(line_t *m, const limb *d, int nd) { memcpy(m->d, d, (size_t)nd * sizeof(limb)); }
static inline void put_seq(line_t *m, int nl, uint64_t seq) { (void)nl; SEQ_ST(&m->seq, seq); }
// the time-triggered first poll: t[0] = ticks at the last arrival, t[1] = smoothed interval
static inline void msg_hold(uint64_t *t) { if (MSGT && t[1]) { uint64_t tg = t[0] + t[1] - t[1] / 10; while (ticks() < tg) relax(); } }
static inline void msg_seen(uint64_t *t) { if (MSGT) { uint64_t now = ticks(); if (t[0]) t[1] = t[1] ? (3 * t[1] + (now - t[0])) / 4 : now - t[0]; t[0] = now; } }
static inline void prefetch_lines(const line_t *m, int nl) { const char *p = (const char *)m; for (int l = 0; l < nl; l++) __builtin_prefetch(p + 64 * l, 0, 3); }
static inline void prefetchw_lines(line_t *m, int nl) { char *p = (char *)m; for (int l = 0; l < nl; l++) __builtin_prefetch(p + 64 * l, 1, 3); }
static inline void get_data(limb *d, const line_t *m, int nd) { memcpy(d, m->d, (size_t)nd * sizeof(limb)); }
// wait until a and b carry seq; contiguous slot uses 1 sequence word + parallel prefetch of remaining cache lines
static inline void wait2(const line_t *a, int na, const line_t *b, int nb, uint64_t seq) {
  for (;;) {
    int ok = 1;
    if (na) { uint64_t s = SEQ_LD(&a->seq); ok &= s == seq; CHECK(s <= seq, "message overrun"); }
    if (nb) { uint64_t s = SEQ_LD(&b->seq); ok &= s == seq; CHECK(s <= seq, "message overrun"); }
    if (ok) break;
    relax();
  }
  FENCE_ACQ();
  if (na > 1) { const char *pa = (const char *)a; for (int l = 1; l < na; l++) __builtin_prefetch(pa + 64 * l, 0, 3); }
  if (nb > 1) { const char *pb = (const char *)b; for (int l = 1; l < nb; l++) __builtin_prefetch(pb + 64 * l, 0, 3); }
}
typedef struct { line_t *m; uint64_t g; } emit_ctx_t;
static void emit_slot_cb(void *v, const limb *r, int nd) {
  emit_ctx_t *e = (emit_ctx_t *)v;
  put_data(e->m, r, nd);
  FENCE_REL();
  put_seq(e->m, 1, e->g);
}

// acc[0..an) += v[0..vn); limbs of v at or above an must be 0 and the sum must fit
static inline void addto(limb *acc, int an, const limb *v, int vn) {
  int m = vn < an ? vn : an;
  limb cy = m ? mpn_add_n(acc, acc, v, m) : 0;
  if (m < an && cy) cy = mpn_add_1(acc + m, acc + m, an - m, cy);
  CHECK(cy == 0, "chunk overflow");
  for (int i = m; i < vn; i++) CHECK(v[i] == 0, "chunk overflow (high limbs)");
}
// r[0..c) = (a[0..an) * P) mod B
static inline void mullo(limb *r, const limb *a, int an, const limb *P, int c) {
  if (an > c) an = c;
  memset(r, 0, c * sizeof(limb));
  for (int i = 0; i < an; i++) if (a[i]) mpn_addmul_1(r + i, P, c - i, a[i]);
}
// ---- small products by P: product scanning (Comba), fully unrolled for the shapes the stages use ------------
#if defined(__aarch64__)
#define MAC(x, y) do { limb l_, h_; __asm__("mul %0, %2, %3\n\tumulh %1, %2, %3" : "=&r"(l_), "=r"(h_) : "r"(x), "r"(y)); \
  __asm__("adds %0, %0, %3\n\tadcs %1, %1, %4\n\tadc %2, %2, xzr" : "+r"(c0), "+r"(c1), "+r"(c2) : "r"(l_), "r"(h_) : "cc"); } while (0)
#elif defined(__x86_64__)
#define MAC(x, y) do { unsigned __int128 t_ = (unsigned __int128)(x) * (y); limb l_ = (limb)t_, h_ = (limb)(t_ >> 64); \
  __asm__("add %3, %0\n\tadc %4, %1\n\tadc $0, %2" : "+r"(c0), "+r"(c1), "+r"(c2) : "r"(l_), "r"(h_) : "cc"); } while (0)
#else
#define MAC(x, y) do { unsigned __int128 t_ = (unsigned __int128)(x) * (y), s_ = ((unsigned __int128)c1 << 64 | c0) + t_; \
  c2 += s_ < t_; c0 = (limb)s_; c1 = (limb)(s_ >> 64); } while (0)
#endif
// r[0..kmax) = the low kmax limbs of a[0..an) * b[0..bn)  (kmax = an + bn: the whole product)
static inline __attribute__((always_inline)) void comba(limb *restrict r, const limb *restrict a, const int an, const limb *restrict b, const int bn, const int kmax) {
  limb c0 = 0, c1 = 0, c2 = 0;
  _Pragma("GCC unroll 128")
  for (int k = 0; k < kmax; k++) {
    int i0 = k - (bn - 1) > 0 ? k - (bn - 1) : 0, i1 = k < an - 1 ? k : an - 1;
    _Pragma("GCC unroll 64")
    for (int i = i0; i <= i1; i++) MAC(a[i], b[k - i]);
    r[k] = c0; c0 = c1; c1 = c2; c2 = 0;
  }
}
#define KSEL(c, an) ((c) * 64 + (an))
// columns [k0, k1) of a x b, the carry state (3 limbs) in and out through cs: one product in two parts
static inline __attribute__((always_inline)) void comba_rng(limb *restrict r, const limb *restrict a, const int an, const limb *restrict b, const int bn, const int k0, const int k1, limb *cs) {
  limb c0 = cs[0], c1 = cs[1], c2 = cs[2];
  _Pragma("GCC unroll 128")
  for (int k = k0; k < k1; k++) {
    int i0 = k - (bn - 1) > 0 ? k - (bn - 1) : 0, i1 = k < an - 1 ? k : an - 1;
    _Pragma("GCC unroll 64")
    for (int i = i0; i <= i1; i++) MAC(a[i], b[k - i]);
    r[k] = c0; c0 = c1; c1 = c2; c2 = 0;
  }
  cs[0] = c0; cs[1] = c1; cs[2] = c2;
}

// ---- column slices of a schoolbook product (the pipeline depth's product q 3^(64K), computed by the stages) ------
// r[0 .. (k1-k0)+3) = sum over k0 <= k < k1 of col_k 2^(64(k-k0)), col_k = sum_i a[i] b[k-i]  (an, bn >= 1). The
// columns' carries stay inside the slice (it is one redundant piece; the one below's overflow is not added in).
#define MACA(x, y, A) do { limb l_, h_; __asm__("mul %0, %2, %3\n\tumulh %1, %2, %3" : "=&r"(l_), "=r"(h_) : "r"(x), "r"(y)); \
  __asm__("adds %0, %0, %3\n\tadcs %1, %1, %4\n\tadc %2, %2, xzr" : "+r"(A[0]), "+r"(A[1]), "+r"(A[2]) : "r"(l_), "r"(h_) : "cc"); } while (0)
#if !defined(__aarch64__)
#undef MACA
#define MACA(x, y, A) do { unsigned __int128 t_ = (unsigned __int128)(x) * (y), s_ = ((unsigned __int128)A[1] << 64 | A[0]) + t_; \
  A[2] += s_ < t_; A[0] = (limb)s_; A[1] = (limb)(s_ >> 64); } while (0)
#endif
static inline size_t cs_i0(size_t k, size_t bn) { return k + 1 > bn ? k + 1 - bn : 0; }
static inline size_t cs_i1(size_t k, size_t an) { return k < an - 1 ? k : an - 1; }       // i in [i0, i1]
// add the 3-word column total (carry in + acc) into the running carry, emit the low limb
static inline limb cs_emit(limb *cr, const limb *acc) {
  limb s0 = cr[0] + acc[0], c = s0 < acc[0];
  limb t1 = cr[1] + c; c = t1 < c; limb s1 = t1 + acc[1]; c += s1 < acc[1];
  limb s2 = cr[2] + acc[2] + c;
  cr[0] = s1; cr[1] = s2; cr[2] = 0;
  return s0;
}
#if defined(__aarch64__)
#define MAC3(x, y, s0, s1, s2) do { limb l_, h_; __asm__("mul %0, %2, %3\n\tumulh %1, %2, %3" : "=&r"(l_), "=r"(h_) : "r"(x), "r"(y)); \
  __asm__("adds %0, %0, %3\n\tadcs %1, %1, %4\n\tadc %2, %2, xzr" : "+r"(s0), "+r"(s1), "+r"(s2) : "r"(l_), "r"(h_) : "cc"); } while (0)
#else
#define MAC3(x, y, s0, s1, s2) do { unsigned __int128 t_ = (unsigned __int128)(x) * (y), u_ = ((unsigned __int128)(s1) << 64 | (s0)) + t_; \
  (s2) += u_ < t_; (s0) = (limb)u_; (s1) = (limb)(u_ >> 64); } while (0)
#endif
static inline void add3(limb *A, limb s0, limb s1, limb s2) {      // A[0..3) += (s0, s1, s2)
  limb t0 = A[0] + s0, c = t0 < s0; limb t1 = A[1] + c; c = t1 < c; limb u1 = t1 + s1; c += u1 < s1;
  A[0] = t0; A[1] = u1; A[2] += s2 + c;
}
static void colslice(limb *r, const limb *a, size_t an, const limb *b, size_t bn, size_t k0, size_t k1) {
  limb cr[3] = {0, 0, 0};
  size_t k = k0;
  for (; k + 4 <= k1; k += 4) {
    limb E[4][3] = {{0}};                                    // edges: each column's i outside the common range
    size_t lo = cs_i0(k + 3, bn), hi = cs_i1(k, an);
    for (int t = 0; t < 4; t++) {
      size_t i0 = cs_i0(k + t, bn), i1 = cs_i1(k + t, an);
      for (size_t i = i0; i <= i1 && i < lo; i++) MACA(a[i], b[k + t - i], E[t]);
      for (size_t i = (hi + 1 > i0 ? hi + 1 : i0); i <= i1; i++) if (i >= lo) MACA(a[i], b[k + t - i], E[t]);
    }
    limb p0 = 0, p1 = 0, p2 = 0, q0 = 0, q1 = 0, q2 = 0, u0 = 0, u1 = 0, u2 = 0, v0 = 0, v1 = 0, v2 = 0;
    if (lo <= hi) {
      limb b1 = b[k + 1 - lo], b2 = b[k + 2 - lo], b3 = b[k + 3 - lo];
      const limb *bp = b + k - lo;
      size_t i = lo;
      for (; i + 4 <= hi + 1; i += 4, bp -= 4) {                // unrolled by 4: the window rotates through names
        limb x = a[i], y = a[i + 1], z = a[i + 2], w = a[i + 3], n0 = bp[0], n1 = bp[-1], n2 = bp[-2], n3 = bp[-3];
        MAC3(x, n0, p0, p1, p2); MAC3(x, b1, q0, q1, q2); MAC3(x, b2, u0, u1, u2); MAC3(x, b3, v0, v1, v2);
        MAC3(y, n1, p0, p1, p2); MAC3(y, n0, q0, q1, q2); MAC3(y, b1, u0, u1, u2); MAC3(y, b2, v0, v1, v2);
        MAC3(z, n2, p0, p1, p2); MAC3(z, n1, q0, q1, q2); MAC3(z, n0, u0, u1, u2); MAC3(z, b1, v0, v1, v2);
        MAC3(w, n3, p0, p1, p2); MAC3(w, n2, q0, q1, q2); MAC3(w, n1, u0, u1, u2); MAC3(w, n0, v0, v1, v2);
        b1 = n3; b2 = n2; b3 = n1;
      }
      for (; i <= hi; i++, bp--) {                                // a[i] against b[k-i .. k+3-i]: one new b per i
        limb x = a[i], b0 = *bp;
        MAC3(x, b0, p0, p1, p2); MAC3(x, b1, q0, q1, q2); MAC3(x, b2, u0, u1, u2); MAC3(x, b3, v0, v1, v2);
        b3 = b2; b2 = b1; b1 = b0;
      }
    }
    add3(E[0], p0, p1, p2); add3(E[1], q0, q1, q2); add3(E[2], u0, u1, u2); add3(E[3], v0, v1, v2);
    r[k - k0] = cs_emit(cr, E[0]); r[k + 1 - k0] = cs_emit(cr, E[1]); r[k + 2 - k0] = cs_emit(cr, E[2]); r[k + 3 - k0] = cs_emit(cr, E[3]);
  }
  for (; k < k1; k++) {
    limb A[3] = {0, 0, 0};
    size_t i0 = cs_i0(k, bn), i1 = cs_i1(k, an);
    for (size_t i = i0; i <= i1; i++) MACA(a[i], b[k - i], A);
    r[k - k0] = cs_emit(cr, A);
  }
  r[k1 - k0] = cr[0]; r[k1 - k0 + 1] = cr[1]; r[k1 - k0 + 2] = cr[2];
}
// r[0 .. an+pn) = a[0..an) * P
static void pmul(int kern, limb *r, const limb *a, int an, const limb *P, int pn, int c) {
  if (kern) switch (KSEL(c, an)) {
    case KSEL(16, 17): comba(r, a, 17, P, 26, 43); return;
    case KSEL(16, 11): comba(r, a, 11, P, 26, 37); return;
    case KSEL(12, 13): comba(r, a, 13, P, 20, 33); return;
    case KSEL(12, 9): comba(r, a, 9, P, 20, 29); return;
    case KSEL(8, 9): comba(r, a, 9, P, 13, 22); return;
    case KSEL(8, 6): comba(r, a, 6, P, 13, 19); return;
    case KSEL(32, 33): comba(r, a, 33, P, 51, 84); return;
    case KSEL(32, 20): comba(r, a, 20, P, 51, 71); return;
    case KSEL(4, 5): comba(r, a, 5, P, 7, 12); return;
    case KSEL(4, 4): comba(r, a, 4, P, 7, 11); return;
    default: break;
  }
  mpn_mul(r, P, pn, a, an);
}
// r[0..c) = (a[0..an) * P) mod B
static void pmullo(int kern, limb *r, const limb *a, int an, const limb *P, int c) {
  if (an > c) an = c;
  if (kern) switch (KSEL(c, an)) {
    case KSEL(16, 16): comba(r, a, 16, P, 16, 16); return;
    case KSEL(16, 11): comba(r, a, 11, P, 16, 16); return;
    case KSEL(12, 12): comba(r, a, 12, P, 12, 12); return;
    case KSEL(12, 9): comba(r, a, 9, P, 12, 12); return;
    case KSEL(8, 8): comba(r, a, 8, P, 8, 8); return;
    case KSEL(8, 6): comba(r, a, 6, P, 8, 8); return;
    case KSEL(4, 4): comba(r, a, 4, P, 4, 4); return;
    case KSEL(32, 32): comba(r, a, 32, P, 32, 32); return;
    case KSEL(32, 20): comba(r, a, 20, P, 32, 32); return;
    default: break;
  }
  mullo(r, a, an, P, c);
}
// the same, the unrolled kernel for the shapes it has (faster than GMP's addmul_1 loop for short products)
static void pmullo_fast(limb *r, const limb *a, int an, const limb *P, int c) { pmullo(1, r, a, an, P, c); }
#ifdef __AVX512IFMA__
static inline void pmul_p(const pipe_t *p, limb *r, const limb *a, int an) {
  if (!ifma_pmul(&p->ifma_p, r, a, an, p->pn)) pmul(p->kern, r, a, an, p->P, p->pn, p->c);
}
static inline void pmullo_p(const pipe_t *p, limb *r, const limb *a, int an) {
  if (!ifma_pmullo(&p->ifma_p, r, a, an, p->c)) pmullo_fast(r, a, an, p->P, p->c);
}
#else
static inline void pmul_p(const pipe_t *p, limb *r, const limb *a, int an) { pmul(p->kern, r, a, an, p->P, p->pn, p->c); }
static inline void pmullo_p(const pipe_t *p, limb *r, const limb *a, int an) { pmullo_fast(r, a, an, p->P, p->c); }
#endif
// ---- the leaf: H^(64c)(X) for X < B, LOWLEVEL's 40-step passes (ll2_A's algorithm) on exactly c limbs ------------
// Only the multiply loop of each pass differs (PIPE_LEAFMUL, compile time): 0 ll2_mul1c (LOWLEVEL, 4 limbs per
// iteration), 1 GMP's mpn_mul_1 + mpn_add_1 for the carry-in, 2 an 8-limb-per-iteration arm64 loop.
#ifndef PIPE_LEAFMUL
#define PIPE_LEAFMUL 0
#endif
#if PIPE_LEAFMUL == 2 && defined(__aarch64__)
static inline limb mul1c_leaf(limb *p, size_t n, uint64_t C, limb cin) {
  limb c = cin; size_t i = 0;
  for (; i + 8 <= n; i += 8) {                     // UMULH into h_k first, then MUL in place: 8 + 8 + 3 registers
    limb a0, a1, a2, a3, a4, a5, a6, a7, h0, h1, h2, h3, h4, h5, h6, h7;
    __asm__("ldp %[a0], %[a1], [%[p]]\n\t" "ldp %[a2], %[a3], [%[p], #16]\n\t"
            "ldp %[a4], %[a5], [%[p], #32]\n\t" "ldp %[a6], %[a7], [%[p], #48]\n\t"
            "umulh %[h0], %[a0], %[C]\n\t" "mul %[a0], %[a0], %[C]\n\t"
            "umulh %[h1], %[a1], %[C]\n\t" "mul %[a1], %[a1], %[C]\n\t"
            "umulh %[h2], %[a2], %[C]\n\t" "mul %[a2], %[a2], %[C]\n\t"
            "umulh %[h3], %[a3], %[C]\n\t" "mul %[a3], %[a3], %[C]\n\t"
            "umulh %[h4], %[a4], %[C]\n\t" "mul %[a4], %[a4], %[C]\n\t"
            "umulh %[h5], %[a5], %[C]\n\t" "mul %[a5], %[a5], %[C]\n\t"
            "umulh %[h6], %[a6], %[C]\n\t" "mul %[a6], %[a6], %[C]\n\t"
            "umulh %[h7], %[a7], %[C]\n\t" "mul %[a7], %[a7], %[C]\n\t"
            "adds %[a0], %[a0], %[c]\n\t" "adcs %[a1], %[a1], %[h0]\n\t" "adcs %[a2], %[a2], %[h1]\n\t"
            "adcs %[a3], %[a3], %[h2]\n\t" "adcs %[a4], %[a4], %[h3]\n\t" "adcs %[a5], %[a5], %[h4]\n\t"
            "adcs %[a6], %[a6], %[h5]\n\t" "adcs %[a7], %[a7], %[h6]\n\t" "adc %[c], %[h7], xzr\n\t"
            "stp %[a0], %[a1], [%[p]]\n\t" "stp %[a2], %[a3], [%[p], #16]\n\t"
            "stp %[a4], %[a5], [%[p], #32]\n\t" "stp %[a6], %[a7], [%[p], #48]\n\t"
            : [a0] "=&r"(a0), [a1] "=&r"(a1), [a2] "=&r"(a2), [a3] "=&r"(a3), [a4] "=&r"(a4), [a5] "=&r"(a5),
              [a6] "=&r"(a6), [a7] "=&r"(a7), [h0] "=&r"(h0), [h1] "=&r"(h1), [h2] "=&r"(h2), [h3] "=&r"(h3),
              [h4] "=&r"(h4), [h5] "=&r"(h5), [h6] "=&r"(h6), [h7] "=&r"(h7), [c] "+r"(c)
            : [p] "r"(p + i), [C] "r"(C) : "cc", "memory");
  }
  if (i < n) c = ll2_mul1c(p + i, n - i, C, c);
  return c;
}
#elif PIPE_LEAFMUL == 1
static inline limb mul1c_leaf(limb *p, size_t n, uint64_t C, limb cin) {
  if (!n) return cin;
  limb c = mpn_mul_1(p, p, n, C);
  if (cin) c += mpn_add_1(p, p, n, cin);
  return c;
}
#else
static inline limb mul1c_leaf(limb *p, size_t n, uint64_t C, limb cin) { return ll2_mul1c(p, n, C, cin); }
#endif
#if PIPE_LEAFREC
// c = 16 only (build with -DLL2_TB=13): 26 passes of 39 steps + one of 10, the number in memory, passes unrolled,
// no normalization, and the lead's index recurrence for the leaf rounds (s' = u' + LOW[s] on the chain; the next
// pass's input (A + h) mod 2^39 with A = (r 3^39) >> o2 known before h; the next pass's rounds ahead of this pass's
// limb multiply). Same code as leafbench.c's v_rec2 (bit-exact against ll2_A there and in pipetest).
#if LL2_TB != 13
#error "PIPE_LEAFREC needs LL2_TB 13"
#endif
#define RKP 39
#define RNPASS ((64 * 16 + RKP - 1) / RKP)
#define RM ((1u << LL2_TB) - 1)
#define RC LL2_P3[LL2_TB]
static uint16_t LOWr[2 << LL2_TB]; static uint32_t HITr[1 << LL2_TB];
static void rec_init(void) { for (uint32_t i = 0; i < (1u << LL2_TB); i++) HITr[i] = LL2_T[LL2_TB][i];
  for (uint32_t x = 0; x < (2u << LL2_TB); x++) LOWr[x] = (uint16_t)(HITr[x & RM] & RM); }
#define REC_INIT() rec_init()
static void leaf16rec(limb *O, const limb *X, int pn) {
  limb buf[64] __attribute__((aligned(64)));
  memcpy(buf, X, 16 * sizeof(limb)); buf[16] = 0; buf[16 + 1] = 0;
  limb *q = buf; size_t n = 16; unsigned off = 0; uint64_t steps = 64 * 16;
  uint64_t w0 = q[0] & ((1ull << RKP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0, h;
#define REC_ROUNDS(k_) do { if ((k_) == RKP) { \
      _Pragma("GCC unroll 4") for (int rr = 0; rr < RKP / LL2_TB - 1; rr++) { uint64_t s_ = u + LOWr[s]; uint64_t t_ = hi * RC + HITr[s & RM]; hi = t_ >> LL2_TB; u = (hi * RC) & RM; s = s_; } \
      h = hi * RC + HITr[s & RM]; ls = LOWr[s]; } else h = LL2_T[(k_) <= LL2_TB ? (k_) : 0][s & ((1ull << ((k_) & 63)) - 1)]; } while (0)
  REC_ROUNDS(RKP);
#pragma GCC unroll 32
  for (int pass = 0; pass < RNPASS; pass++) {
    int k = steps >= RKP ? RKP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= RKP ? RKP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == RKP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
      REC_ROUNDS(k2);                                      // h for pass p + 1, before this pass's limb multiply
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  CHECK(n <= (size_t)pn, "leaf longer than P");
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < (size_t)pn; i++) O[i] = 0;
}
// c = 12 recurrence leaf: 19 passes of 39 steps + 1 pass of 27 steps = 768 steps (300 MACs vs 552 for c=16)
static void leaf12rec(limb *O, const limb *X, int pn) {
  limb buf[48] __attribute__((aligned(64)));
  memcpy(buf, X, 12 * sizeof(limb)); buf[12] = 0; buf[13] = 0;
  limb *q = buf; size_t n = 12; unsigned off = 0; uint64_t steps = 64 * 12;
  uint64_t w0 = q[0] & ((1ull << RKP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0, h;
  REC_ROUNDS(RKP);
#pragma GCC unroll 24
  for (int pass = 0; pass < 20; pass++) {
    int k = steps >= RKP ? RKP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= RKP ? RKP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == RKP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
      if (k2 == RKP) { REC_ROUNDS(RKP); }
      else { /* k2 == 27: two 13-step rounds + 1 step */
        uint64_t s1 = u + LOWr[s];
        uint64_t tt = hi * RC + HITr[s & RM];
        uint64_t h26 = (tt >> LL2_TB) * RC + HITr[s1 & RM];
        h = h26 + (h26 >> 1);
      }
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  CHECK(n <= (size_t)pn, "leaf longer than P");
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < (size_t)pn; i++) O[i] = 0;
}
// c = 20 recurrence leaf: 32 passes of 39 steps + 1 pass of 32 steps (13+13+6) = 1280 steps
static void leaf20rec(limb *O, const limb *X, int pn) {
  limb buf[80] __attribute__((aligned(64)));
  memcpy(buf, X, 20 * sizeof(limb)); buf[20] = 0; buf[21] = 0;
  limb *q = buf; size_t n = 20; unsigned off = 0; uint64_t steps = 64 * 20;
  uint64_t w0 = q[0] & ((1ull << RKP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0, h;
  REC_ROUNDS(RKP);
#pragma GCC unroll 36
  for (int pass = 0; pass < 33; pass++) {
    int k = steps >= RKP ? RKP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= RKP ? RKP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == RKP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
      if (k2 == RKP) { REC_ROUNDS(RKP); }
      else { /* k2 == 32: two 13-step rounds + 6 steps */
        uint64_t s1 = u + LOWr[s];
        uint64_t tt = hi * RC + HITr[s & RM];
        uint64_t h26 = (tt >> LL2_TB) * RC + HITr[s1 & RM];
        h = (h26 >> 6) * LL2_P3[6] + LL2_T[6][h26 & 63];
      }
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  CHECK(n <= (size_t)pn, "leaf longer than P");
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < (size_t)pn; i++) O[i] = 0;
}
// c = 24 recurrence leaf: 39 passes of 39 steps + 1 pass of 15 steps (13+2) = 1536 steps
static void leaf24rec(limb *O, const limb *X, int pn) {
  limb buf[96] __attribute__((aligned(64)));
  memcpy(buf, X, 24 * sizeof(limb)); buf[24] = 0; buf[25] = 0;
  limb *q = buf; size_t n = 24; unsigned off = 0; uint64_t steps = 64 * 24;
  uint64_t w0 = q[0] & ((1ull << RKP) - 1);
  uint64_t s = w0 & RM, hi = w0 >> LL2_TB, u = (hi * RC) & RM, ls = 0, h;
  REC_ROUNDS(RKP);
#pragma GCC unroll 40
  for (int pass = 0; pass < 40; pass++) {
    int k = steps >= RKP ? RKP : (int)steps;
    steps -= (uint64_t)k;
    int k2 = steps >= RKP ? RKP : (int)steps;
    const uint64_t C = LL2_P3[k];
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    limb l0 = q[0], l1 = q[1];
    limb r0 = o2 ? l0 & ~((1ULL << o2) - 1) : l0;
    ll2_u128 P0 = (ll2_u128)r0 * C, P1 = (ll2_u128)l1 * C;
    ll2_u128 t0 = P0 + (limb)(o2 ? h << o2 : h);
    ll2_u128 t1 = P1 + (limb)(t0 >> 64) + (limb)(o2 ? h >> (64 - o2) : 0);
    if (k2) {
      uint64_t A = o2 ? (uint64_t)((((ll2_u128)((limb)(P0 >> 64) + (limb)P1)) << 64 | (limb)P0) >> o2) : (uint64_t)(limb)P0;
      s = (k == RKP) ? (((A + u) & RM) + ls) : ((A + h) & RM);
      uint64_t w_ = (A + h) & ((1ull << k2) - 1); hi = w_ >> LL2_TB; u = (hi * RC) & RM;
      if (k2 == RKP) { REC_ROUNDS(RKP); }
      else { /* k2 == 15: one 13-step round + 2 steps */
        uint64_t h13 = hi * RC + HITr[s & RM];
        h = (h13 >> 2) * LL2_P3[2] + LL2_T[2][h13 & 3];
      }
    }
    q[0] = (limb)t0; q[1] = (limb)t1;
    size_t m = n < 2 ? 2 : n;
    q[m] = ll2_mul1c(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1; q[n] = 0; q[n + 1] = 0;
    off = o2;
  }
  while (n && !q[n - 1]) n--;
  CHECK(n <= (size_t)pn, "leaf longer than P");
  memcpy(O, q, n * sizeof(limb));
  for (size_t i = n; i < (size_t)pn; i++) O[i] = 0;
}
#else
#define REC_INIT() ((void)0)
#endif
#if PIPE_LEAFASM && !defined(__aarch64__)
#undef PIPE_LEAFASM
#endif
#if PIPE_LEAFASM
#if !PIPE_LEAFREC
#error "PIPE_LEAFASM needs PIPE_LEAFREC (its tables)"
#endif
// the generated aarch64 leaf (gen_leafasm.py: leaf16_asm.S, 1 = sequential; leaf16_asm_i.S, 2 = the next pass's rounds
// interleaved with this pass's multiply), the same algorithm as leaf16rec
void leaf16_asm(uint64_t *O, const uint64_t *X, const uint16_t *LOW, const uint32_t *HIT, const uint32_t *T10);
void leaf16_asm_i(uint64_t *O, const uint64_t *X, const uint16_t *LOW, const uint32_t *HIT, const uint32_t *T10);
#endif
#if defined(__AVX512IFMA__) && PIPE_LEAFREC
static int OLDLEAF = -1;   // env PIPE_IFMA_OLDLEAF=1: the earlier IFMA leaves (A/B timing)
// O[0..pn) = H^(64c)(X + v B) = H^(64c)(X) + v P for v <= 3 with the Zen 5 IFMA leaves; returns 0 (nothing done) for
// shapes they do not cover
static int leafc_v(limb *O, const limb *X, limb v, int c, int pn) {
  if (__builtin_expect(OLDLEAF < 0, 0)) OLDLEAF = getenv("PIPE_IFMA_OLDLEAF") && atoi(getenv("PIPE_IFMA_OLDLEAF")) > 0;
  if (OLDLEAF || v > 3) return 0;
  if (c == 32 && pn >= 51) { leaf32_ifma52a(O, X, v, pn, HITr); return 1; }
  if (c == 16 && pn >= 26) { leaf16_ifma52a(O, X, v, pn, HITr); return 1; }
  if (c == 24 && pn >= 39) { leaf24_ifma52a(O, X, v, pn, HITr); return 1; }
  if (c == 20 && pn >= 32) { leaf20_ifma52a(O, X, v, pn, HITr); return 1; }
  return 0;
}
#else
static int leafc_v(limb *O, const limb *X, limb v, int c, int pn) { (void)O; (void)X; (void)v; (void)c; (void)pn; return 0; }
#endif
// O[0..pn) = H^(64c)(X[0..c)), zero-padded (ll2_A with its multiply loop replaced; same arithmetic)
static void leafc(limb *O, const limb *X, int c, int pn) {
  if (leafc_v(O, X, 0, c, pn)) return;
#if defined(__AVX512IFMA__) && PIPE_LEAFREC
  if (c == 16 && pn >= 26) { leaf16_ifma52(O, X, pn, HITr); return; }
  if (c == 20 && pn >= 32) { leaf20_ifma52(O, X, pn, HITr); return; }
  if (c == 24 && pn >= 39) { leaf24_ifma52(O, X, pn, HITr); return; }
  if (c == 32 && pn >= 51) { leaf32_ifma52(O, X, pn, HITr); return; }
#endif
#if PIPE_LEAFASM
  if (c == 16 && pn >= 26) {
    if (PIPE_LEAFASM == 2) leaf16_asm_i(O, X, LOWr, HITr, LL2_T[10]); else leaf16_asm(O, X, LOWr, HITr, LL2_T[10]);
    for (int i = 26; i < pn; i++) O[i] = 0;
    return;
  }
#endif
#if PIPE_LEAFREC
  if (c == 16) { leaf16rec(O, X, pn); return; }
  if (c == 12) { leaf12rec(O, X, pn); return; }
  if (c == 20) { leaf20rec(O, X, pn); return; }
  if (c == 24) { leaf24rec(O, X, pn); return; }
#endif
  limb buf[2 * MAXPN + 8];
  size_t n = (size_t)c;
  while (n && !X[n - 1]) n--;
  memset(O, 0, pn * sizeof(limb));
  if (!n) return;
  memcpy(buf, X, n * sizeof(limb)); buf[n] = 0; buf[n + 1] = 0;
  limb *q = buf;
  unsigned off = 0;
  uint64_t steps = 64 * (uint64_t)c;
  int k = steps >= 40 ? 40 : (int)steps;
  uint64_t h = ll2_leaf(q[0] & ((1ULL << k) - 1), k);
  while (steps) {
    const uint64_t C = LL2_P3[k];
    steps -= (uint64_t)k;
    unsigned o2 = off + (unsigned)k;
    if (o2 >= 64) { q++; n--; o2 -= 64; }
    if (n < 2) { q[n] = 0; q[n + 1] = 0; }
    limb r0 = o2 ? q[0] & ~((1ULL << o2) - 1) : q[0];
    limb hl = (limb)h << o2, hh = o2 ? (limb)(h >> (64 - o2)) : 0;
    ll2_u128 t0 = (ll2_u128)r0 * C + hl;
    ll2_u128 t1 = (ll2_u128)q[1] * C + (limb)(t0 >> 64) + hh;
    limb y0 = (limb)t0, y1 = (limb)t1;
    int k2 = steps >= 40 ? 40 : (int)steps;
    uint64_t hn = 0;
    if (k2) { ll2_u128 w = ((ll2_u128)y1 << 64 | y0) >> o2; hn = ll2_leaf((uint64_t)w & ((1ULL << k2) - 1), k2); }
    q[0] = y0; q[1] = y1;
    size_t m = n < 2 ? 2 : n;
    q[m] = mul1c_leaf(q + 2, m - 2, C, (limb)(t1 >> 64));
    n = m + 1;
    while (n && !q[n - 1]) n--;
    q[n] = 0; q[n + 1] = 0;
    off = o2; h = hn; k = k2;
  }
  CHECK(n <= (size_t)pn, "leaf longer than P");
  memcpy(O, q, n * sizeof(limb));
}

static inline void load_chunk(limb *Y, const limb *in, size_t n, int j, int c) {
  size_t lo = (size_t)j * c, k = lo < n ? (n - lo < (size_t)c ? n - lo : (size_t)c) : 0;
  if (k) memcpy(Y, in + lo, k * sizeof(limb));
  memset(Y + k, 0, (c + 1 - k) * sizeof(limb));
}

// ---- stages j >= 1 --------------------------------------------------------------------------------
static void run_stage(pipe_t *p, stage_t *me, const limb *in, size_t n, uint64_t nb, uint64_t g0, limb *out, uint64_t job) {
  const int c = p->c, pn = p->pn, nu = p->nu, nld = p->nld, nlu = p->nlu, j = me->j;
  const uint64_t bits0 = 64 * (uint64_t)n, E = p->E;
  stage_t *lo = &p->st[j - 1], *hi = j + 1 < p->S ? &p->st[j + 1] : 0;
  limb Y[MAXC + 2], Pi[MAXC + 1 + MAXPN + 2], T[2 * MAXPN + 2], U[MAXPN + 4], Z1[MAXPN];
  const int split1 = p->mode == 1 && j == 1;    // Y holds R_1; chunk 1 = R_1 + Z1 of stage 0's previous block
  const int split3 = p->mode == 3 && j == 1;    // Y holds R_1; (R_1 P) mod B early, then (R_1 + Z1) P
  const int split2 = p->mode == 2 && j == 1;    // Y holds R_1; stage 1 adds Z1 P to R_1 P once Z1 arrives
  const int split4 = p->mode == 4 && j == 1;    // Y holds R_1; stage 1b computes Z1 P in parallel and sends L_Z to stage 0, (M_Z, U_Z) to stage 1
  limb mz[MAXC + MAXPN]; int have_mz = 0;
  uint64_t t0 = ticks(), tw = 0, mt[2] = {0, 0};
  load_chunk(Y, in, n, j, c);
  for (uint64_t b = 0; b < nb; b++) {
    uint64_t g = g0 + b, ta = top_of(bits0, b, E, c), tb = top_of(bits0, b + 1, E, c);
    if ((uint64_t)j > tb) continue;                 // chunk stays 0 this block
    int slot = (int)(g & (NSLOT - 1));
    const limb *mid = 0;
    have_mz = 0;
    STRESS();
    if (p->pf >= 2) { if (!split1 && !split2 && !split3 && !split4) prefetch_lines(lo->up.m[slot], nlu); if ((uint64_t)j + 1 <= ta) prefetch_lines(hi->down.m[slot], nld); }
    if ((uint64_t)j <= ta) {
      prefetchw_lines(me->down.m[slot], nld);
      prefetchw_lines(me->up.m[slot], nlu);
    }
    if ((uint64_t)j <= ta && split4) {
      /* Stage 1 in Mode 4: compute R_1 * P, send L_R = Pi[0..c) to Stage 0 immediately! */
#ifdef __AVX512IFMA__
      emit_ctx_t ec = { me->down.m[slot], g };
      if (!p->early || !ifma_pmul_split(&p->ifma_p, Pi, Y, c + 1, pn, c, emit_slot_cb, &ec)) {
        pmul_p(p, Pi, Y, c + 1);
        put_data(me->down.m[slot], Pi, c);
        FENCE_REL(); put_seq(me->down.m[slot], nld, g);
      }
#else
      pmul_p(p, Pi, Y, c + 1);
      put_data(me->down.m[slot], Pi, c);
      FENCE_REL(); put_seq(me->down.m[slot], nld, g);
#endif
      if (__builtin_expect(p->fault_job != 0, 0) && job == p->fault_job && b == 1) Pi[c] ^= 1ull << 17;
      STRESS();
      limb U4[MAXPN];
      memcpy(U4, Pi + 2 * c, nu * sizeof(limb));
      if (b >= 1) {
        uint64_t w0 = BTICKS();
        wait2(p->s1b.up.m[slot], p->nl1b, 0, 0, g);
        tw += BTICKS() - w0;
        get_data(mz, p->s1b.up.m[slot], c + nu);
        addto(U4, nu, mz + c, nu);
        have_mz = 1;
      }
      if ((uint64_t)j + 1 > tb) for (int i = 0; i < nu; i++) CHECK(U4[i] == 0, "lost up piece");
      put_data(me->up.m[slot], U4, nu);
      FENCE_REL(); put_seq(me->up.m[slot], nlu, g);
      mid = Pi + c;
    } else if ((uint64_t)j <= ta && split3) {
      limb lo3[MAXC];
      pmullo_p(p, lo3, Y, c);                      // (R_1 P) mod B: does not depend on stage 0's last block
      put_data(me->down.m[slot], lo3, c);
      FENCE_REL(); put_seq(me->down.m[slot], nld, g);
      STRESS();
      limb Yf[MAXC + 2]; memcpy(Yf, Y, (c + 1) * sizeof(limb));
      if (b) {
        int zs = (int)((g - 1) & (NSLOT - 1));
        uint64_t w0 = BTICKS();
        wait2(p->st[0].up.m[zs], nlu, 0, 0, g - 1);
        tw += BTICKS() - w0;
        get_data(Z1, p->st[0].up.m[zs], nu);
        addto(Yf, c + 1, Z1, nu);                   // chunk 1 = R_1 + Z1
      }
      pmul_p(p, Pi, Yf, c + 1);                     // pieces [1], [2] of (R_1 + Z1) P; stage 0 rebuilds piece [0]
      if (__builtin_expect(p->fault_job != 0, 0) && job == p->fault_job && b == 1) Pi[c] ^= 1ull << 17;   // PIPE_FAULT
      put_data(me->up.m[slot], Pi + 2 * c, nu);
      if ((uint64_t)j + 1 > tb) for (int i = 0; i < nu; i++) CHECK(Pi[2 * c + i] == 0, "lost up piece");
      FENCE_REL(); put_seq(me->up.m[slot], nlu, g);
      mid = Pi + c;
    } else if ((uint64_t)j <= ta) {
      int lo1st = 0;
#ifdef __AVX512IFMA__
      if (p->early && !split1 && !split2) {
        emit_ctx_t ec = { me->down.m[slot], g };
        lo1st = ifma_pmul_split(&p->ifma_p, Pi, Y, c + 1, pn, c, emit_slot_cb, &ec);
      }
#endif
      if (!lo1st && p->early && !split1 && !split2 && c == 16 && pn == 26) {
        lo1st = 1;
        limb cs[3] = {0, 0, 0};
        comba_rng(Pi, Y, 17, p->P, 26, 0, 16, cs);
        put_data(me->down.m[slot], Pi, c);
        FENCE_REL(); put_seq(me->down.m[slot], nld, g);
        STRESS();
        comba_rng(Pi, Y, 17, p->P, 26, 16, 43, cs);
      } else if (!lo1st)
        pmul_p(p, Pi, Y, c + 1);                     // c+1+pn limbs
      if (__builtin_expect(p->fault_job != 0, 0) && j == 1 && job == p->fault_job && b == 1) Pi[c] ^= 1ull << 17;   // PIPE_FAULT
      if (split1) {
        put_data(me->down.m[slot], Pi, c);         // (R_1 P) mod B: stage 0 adds (Z1 P) mod B itself
        FENCE_REL(); put_seq(me->down.m[slot], nld, g);
        STRESS();
        // U = (R_1 P) div B + (Z1 P) div B; pieces [1] = U mod B, [2] = U div B
        int un = pn + 1;
        memcpy(U, Pi + c, (pn + 1) * sizeof(limb)); U[un] = 0; U[un + 1] = 0; un += 2;
        if (b) {
          int zs = (int)((g - 1) & (NSLOT - 1));
          uint64_t w0 = BTICKS();
          wait2(p->st[0].up.m[zs], nlu, 0, 0, g - 1);
          tw += BTICKS() - w0;
          get_data(Z1, p->st[0].up.m[zs], nu);
          pmul_p(p, T, Z1, nu);                    // nu+pn limbs (pn >= nu)
          addto(U, un, T + c, nu + pn - c);
        }
        for (int i = c + nu; i < un; i++) CHECK(U[i] == 0, "up piece too long");
        put_data(me->up.m[slot], U + c, nu);
        mid = U;
      } else {
        if (split2 && b) {                          // Pi_1 = R_1 P + Z1 P, the second part as soon as Z1 is here
          int zs = (int)((g - 1) & (NSLOT - 1));
          uint64_t w0 = BTICKS();
          wait2(p->st[0].up.m[zs], nlu, 0, 0, g - 1);
          tw += BTICKS() - w0;
          get_data(Z1, p->st[0].up.m[zs], nu);
          pmul_p(p, T, Z1, nu);
          addto(Pi, c + 1 + pn, T, nu + pn);
        }
        if (!lo1st) put_data(me->down.m[slot], Pi, c);
        put_data(me->up.m[slot], Pi + 2 * c, nu);
        FENCE_REL();
        if (!lo1st) put_seq(me->down.m[slot], nld, g);
        mid = Pi + c;
      }
      if ((uint64_t)j + 1 > tb) for (int i = 0; i < nu; i++) CHECK((split1 ? U[c + i] : Pi[2 * c + i]) == 0, "lost up piece");
      if (split1) FENCE_REL();
      put_seq(me->up.m[slot], nlu, g);
    }
    STRESS();
    // Y(b+1) = [up piece of j-1] + mid + [down piece of j+1]
    int from_lo = !split1 && !split2 && !split3 && !split4, from_hi = (uint64_t)j + 1 <= ta;
    uint64_t w0 = BTICKS();
    msg_hold(mt);
    wait2(from_lo ? lo->up.m[slot] : 0, from_lo ? nlu : 0, from_hi ? hi->down.m[slot] : 0, from_hi ? nld : 0, g);
    msg_seen(mt);
    tw += BTICKS() - w0;
    if (mid) memcpy(Y, mid, c * sizeof(limb)); else memset(Y, 0, c * sizeof(limb));
    Y[c] = 0;
    if (have_mz) addto(Y, c + 1, mz, c);
    if (from_hi) addto(Y, c + 1, hi->down.m[slot]->d, c);
    if (from_lo) addto(Y, c + 1, lo->up.m[slot]->d, nu);
  }
  // parallel unload: write our low c limbs directly and publish Y[c] to stage 0 (zero serial hops!)
  if (split1 || split2 || split3 || split4) {
    int zs = (int)((g0 + nb - 1) & (NSLOT - 1));
    uint64_t w0 = ticks();
    wait2(p->st[0].up.m[zs], nlu, 0, 0, g0 + nb - 1);
    tw += ticks() - w0;
    get_data(Z1, p->st[0].up.m[zs], nu);
    addto(Y, c + 1, Z1, nu);
  }
  memcpy(out + (size_t)j * c, Y, c * sizeof(limb));
  me->done.hi = Y[c];
  FENCE_REL();
  SEQ_ST(&me->done.seq, job);
  SADD(me->stat.node, ticks() - t0); SADD(me->stat.wait, tw); SADD(me->stat.nodes, 1); SADD(me->stat.blocks, nb);
}

// a folded thread: chunks [j0, j1) (all >= 2, plain stages), each block every chunk's product and sends first, then every
// chunk's receives (its own chunks' pieces are already written), then the unloads in order
static void run_group(pipe_t *p, int j0, int j1, const limb *in, size_t n, uint64_t nb, uint64_t g0, limb *out, uint64_t job) {
  const int c = p->c, pn = p->pn, nu = p->nu, nld = p->nld, nlu = p->nlu;
  const uint64_t bits0 = 64 * (uint64_t)n, E = p->E;
  uint64_t Tn = top_of(bits0, nb, E, c);
  if ((uint64_t)j1 - 1 > Tn) j1 = (int)Tn + 1;      // chunks above the node's top never run (as unfolded stages)
  const int G = j1 - j0;
  limb Y[GMAXF][MAXC + 2], Pi[GMAXF][MAXC + 1 + MAXPN + 2];
  const limb *mid[GMAXF];
  uint64_t t0 = ticks(), tw = 0, mt[GMAXF][2];
  memset(mt, 0, sizeof mt);
  for (int k = 0; k < G; k++) load_chunk(Y[k], in, n, j0 + k, c);
  for (uint64_t b = 0; b < nb; b++) {
    uint64_t g = g0 + b, ta = top_of(bits0, b, E, c), tb = top_of(bits0, b + 1, E, c);
    int slot = (int)(g & (NSLOT - 1));
    STRESS();
    for (int k = 0; k < G; k++) {                    // products and sends
      int j = j0 + k; stage_t *me = &p->st[j];
      mid[k] = 0;
      if ((uint64_t)j > tb || (uint64_t)j > ta) continue;
      int lo1st = 0;
#ifdef __AVX512IFMA__
      if (p->early) {
        emit_ctx_t ec = { me->down.m[slot], g };
        lo1st = ifma_pmul_split(&p->ifma_p, Pi[k], Y[k], c + 1, pn, c, emit_slot_cb, &ec);
      }
#endif
      if (!lo1st && p->early && c == 16 && pn == 26) {
        lo1st = 1;
        limb cs[3] = {0, 0, 0};
        comba_rng(Pi[k], Y[k], 17, p->P, 26, 0, 16, cs);
        put_data(me->down.m[slot], Pi[k], c);
        FENCE_REL(); put_seq(me->down.m[slot], nld, g);
        comba_rng(Pi[k], Y[k], 17, p->P, 26, 16, 43, cs);
      } else if (!lo1st) {
        pmul_p(p, Pi[k], Y[k], c + 1);
        put_data(me->down.m[slot], Pi[k], c);
      }
      put_data(me->up.m[slot], Pi[k] + 2 * c, nu);
      if ((uint64_t)j + 1 > tb) for (int i = 0; i < nu; i++) CHECK(Pi[k][2 * c + i] == 0, "lost up piece");
      FENCE_REL();
      if (!lo1st) put_seq(me->down.m[slot], nld, g);
      put_seq(me->up.m[slot], nlu, g);
      mid[k] = Pi[k] + c;
      STRESS();
    }
    for (int k = 0; k < G; k++) {                    // receives: Y(b+1) = [up of j-1] + mid + [down of j+1]
      int j = j0 + k;
      if ((uint64_t)j > tb) continue;
      stage_t *lo = &p->st[j - 1], *hi = j + 1 < p->S ? &p->st[j + 1] : 0;
      int from_hi = (uint64_t)j + 1 <= ta;
      uint64_t w0 = BTICKS();
      msg_hold(mt[k]);
      wait2(lo->up.m[slot], nlu, from_hi ? hi->down.m[slot] : 0, from_hi ? nld : 0, g);
      msg_seen(mt[k]);
      tw += BTICKS() - w0;
      if (mid[k]) memcpy(Y[k], mid[k], c * sizeof(limb)); else memset(Y[k], 0, c * sizeof(limb));
      Y[k][c] = 0;
      if (from_hi) addto(Y[k], c + 1, hi->down.m[slot]->d, c);
      addto(Y[k], c + 1, lo->up.m[slot]->d, nu);
    }
  }
  for (int k = 0; k < G; k++) {                      // parallel unload: zero serial hops
    int j = j0 + k; stage_t *me = &p->st[j];
    memcpy(out + (size_t)j * c, Y[k], c * sizeof(limb));
    me->done.hi = Y[k][c];
    FENCE_REL();
    SEQ_ST(&me->done.seq, job);
  }
  stage_t *ld = &p->st[j0];
  SADD(ld->stat.node, ticks() - t0); SADD(ld->stat.wait, tw); SADD(ld->stat.nodes, 1); SADD(ld->stat.blocks, nb);
}

static void *stage1b_main(void *arg) {
  pipe_t *p = arg;
  stage_t *me = &p->s1b;
  pthread_setname_np(pthread_self(), "pstage1b");
  if (me->cpu >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(me->cpu, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0);
  const int c = p->c, pn = p->pn, nu = p->nu, nld = p->nld, nlu = p->nlu, nl1b = p->nl1b;
  const uint64_t E = p->E;
  uint64_t seen = 0, last = ticks(), acct = last;
  limb Z1[MAXPN], Pi[2 * MAXPN + 4], out1[MAXC + MAXPN];
  for (;;) {
    uint64_t s = atomic_load_explicit(&p->jobw.w, memory_order_acquire);
    if (s == seen) {
      uint64_t t = ticks();
      if (t - last > p->idle) {
        SADD(me->stat.idle, t - acct);
        struct timespec ts = {0, 20000}; nanosleep(&ts, 0);
        acct = ticks(); SADD(me->stat.nap, acct - t);
      } else relax();
      continue;
    }
    job_t *e = &p->ring[s & 63];
    uint64_t t1 = atomic_load_explicit(&e->tag, memory_order_acquire);
    uint64_t n = atomic_load_explicit(&e->n, memory_order_relaxed), nb = atomic_load_explicit(&e->nb, memory_order_relaxed);
    uint64_t g0 = atomic_load_explicit(&e->g0, memory_order_relaxed), quit = atomic_load_explicit(&e->quit, memory_order_relaxed);
    atomic_thread_fence(memory_order_acquire);
    uint64_t t2 = atomic_load_explicit(&e->tag, memory_order_relaxed);
    if (t1 != s || t2 != s) continue;
    seen = s;
    uint64_t t = ticks(); SADD(me->stat.idle, t - acct); acct = t;
    if (quit) break;
    uint64_t bits0 = 64 * n;
    if (top_of(bits0, nb, E, c) >= 1) {
      uint64_t t0 = ticks(), tw = 0;
      for (uint64_t b = 1; b < nb; b++) {
        uint64_t g = g0 + b, ta = top_of(bits0, b, E, c);
        if (ta < 1) continue;
        int slot = (int)(g & (NSLOT - 1));
        int zs = (int)((g - 1) & (NSLOT - 1));
        uint64_t w0 = BTICKS();
        wait2(p->st[0].up.m[zs], nlu, 0, 0, g - 1);
        tw += BTICKS() - w0;
        get_data(Z1, p->st[0].up.m[zs], nu);
        prefetchw_lines(me->down.m[slot], nld);
        prefetchw_lines(me->up.m[slot], nl1b);
        /* Compute L_Z = (Z1 * P) mod B first and send to Stage 0 immediately! */
#ifdef __AVX512IFMA__
        emit_ctx_t ec = { me->down.m[slot], g };
        if (ifma_pmul_split(&p->ifma_p, Pi, Z1, nu, pn, c, emit_slot_cb, &ec)) {
          /* done: L_Z already emitted, full Pi computed with zero redundant work! */
        } else
#endif
        if (c == 16 && nu == 11 && pn == 26) {
          limb cs[3] = {0, 0, 0};
          comba_rng(Pi, Z1, 11, p->P, 26, 0, 16, cs);
          put_data(me->down.m[slot], Pi, 16);
          FENCE_REL(); put_seq(me->down.m[slot], nld, g);
          comba_rng(Pi, Z1, 11, p->P, 26, 16, 37, cs);
        } else if (c == 12 && nu == 9 && pn == 20) {
          limb cs[3] = {0, 0, 0};
          comba_rng(Pi, Z1, 9, p->P, 20, 0, 12, cs);
          put_data(me->down.m[slot], Pi, 12);
          FENCE_REL(); put_seq(me->down.m[slot], nld, g);
          comba_rng(Pi, Z1, 9, p->P, 20, 12, 29, cs);
        } else {
          pmul_p(p, Pi, Z1, nu);
          put_data(me->down.m[slot], Pi, c);
          FENCE_REL(); put_seq(me->down.m[slot], nld, g);
        }
        int tot = nu + pn;
        for (int i = 0; i < c + nu; i++) out1[i] = (c + i < tot) ? Pi[c + i] : 0;
        put_data(me->up.m[slot], out1, c + nu);
        FENCE_REL(); put_seq(me->up.m[slot], nl1b, g);
      }
      SADD(me->stat.node, ticks() - t0); SADD(me->stat.wait, tw); SADD(me->stat.nodes, 1); SADD(me->stat.blocks, nb > 0 ? nb - 1 : 0);
      last = acct = ticks();
    }
  }
  return 0;
}

static void *stage_main(void *arg) {
  stage_t *me = arg; pipe_t *p = me->p;
  pthread_setname_np(pthread_self(), "pstage");      // processor accounting by thread kind
  if (me->cpu >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(me->cpu, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0);
  // between nodes: spin while the last node this stage worked in ended less than p->idle ago, then nap in 20 us
  // sleeps (no wake-up call needed: the job word is polled). Stages that are idle for several nodes in a row nap too.
  uint64_t seen = 0, last = ticks(), acct = last;
  for (;;) {
    uint64_t s = atomic_load_explicit(&p->jobw.w, memory_order_acquire);
    if (s == seen) {
      uint64_t t = ticks();
      if (t - last > p->idle) {
        SADD(me->stat.idle, t - acct);
        struct timespec ts = {0, 20000}; nanosleep(&ts, 0);
        acct = ticks(); SADD(me->stat.nap, acct - t);
      } else relax();
      continue;
    }
    job_t *e = &p->ring[s & 63];
    uint64_t t1 = atomic_load_explicit(&e->tag, memory_order_acquire);
    const limb *in = (const limb *)atomic_load_explicit(&e->in, memory_order_relaxed);
    limb *out = (limb *)atomic_load_explicit(&e->out, memory_order_relaxed);
    uint64_t n = atomic_load_explicit(&e->n, memory_order_relaxed), nb = atomic_load_explicit(&e->nb, memory_order_relaxed);
    uint64_t g0 = atomic_load_explicit(&e->g0, memory_order_relaxed), quit = atomic_load_explicit(&e->quit, memory_order_relaxed);
    atomic_thread_fence(memory_order_acquire);
    uint64_t t2 = atomic_load_explicit(&e->tag, memory_order_relaxed);
    if (t1 != s || t2 != s) continue;               // entry reused: we were idle for that job, take the newest
    seen = s;
    uint64_t t = ticks(); SADD(me->stat.idle, t - acct); acct = t;
    if (quit) break;
    if ((uint64_t)me->j <= top_of(64 * n, nb, p->E, p->c)) {
      if (me->g1 > me->j + 1) run_group(p, me->j, me->g1, in, n, nb, g0, out, s); else run_stage(p, me, in, n, nb, g0, out, s);
      last = acct = ticks();
    }
  }
  return 0;
}

// ---- the caller: stage 0 ------------------------------------------------------------------------
static void post(pipe_t *p, const limb *in, limb *out, uint64_t n, uint64_t nb, uint64_t g0, uint64_t quit) {
  uint64_t s = ++p->jobs;
  job_t *e = &p->ring[s & 63];
  atomic_store_explicit(&e->tag, ~0ull, memory_order_relaxed);
  atomic_thread_fence(memory_order_release);
  atomic_store_explicit(&e->in, (uintptr_t)in, memory_order_relaxed);
  atomic_store_explicit(&e->out, (uintptr_t)out, memory_order_relaxed);
  atomic_store_explicit(&e->n, n, memory_order_relaxed);
  atomic_store_explicit(&e->nb, nb, memory_order_relaxed);
  atomic_store_explicit(&e->g0, g0, memory_order_relaxed);
  atomic_store_explicit(&e->quit, quit, memory_order_relaxed);
  atomic_store_explicit(&e->tag, s, memory_order_release);
  atomic_store_explicit(&p->jobw.w, s, memory_order_release);
}

int pipe_stages_needed(int c, size_t n, uint64_t K) {
  uint64_t E = (uint64_t)(64.0 * c * 0.58496250072115619) + 1;
  if (!n) return 1;
  return (int)top_of(64 * (uint64_t)n, K / c, E, c) + 1;
}
size_t pipe_outcap(const pipe_t *p, size_t n, uint64_t K) {
  if (!n) return 1;
  uint64_t t = top_of(64 * (uint64_t)n, K / p->c, p->E, p->c);
  if (t >= (uint64_t)p->S) return 0;
  return (size_t)(t + 1) * p->c + 1;
}

// carry-add v at out[off..), out has len limbs
static inline void add_at(limb *out, size_t len, size_t off, const limb *v, size_t vn) {
  while (vn && !v[vn - 1]) vn--;
  if (!vn) return;
  CHECK(off + vn <= len, "result overflow");
  limb cy = mpn_add_n(out + off, out + off, v, vn);
  if (cy) { CHECK(off + vn < len, "result overflow"); cy = mpn_add_1(out + off + vn, out + off + vn, len - off - vn, cy); }
  CHECK(cy == 0, "result overflow");
}

size_t pipe_A(pipe_t *p, limb *out, const limb *in, size_t n, uint64_t K) {
  const int c = p->c, pn = p->pn, nu = p->nu, nld = p->nld, mode = p->mode;
  while (n && !in[n - 1]) n--;
  if (!n) return 0;
  CHECK(K % c == 0, "K not a multiple of c");
  uint64_t nb = K / c, bits0 = 64 * (uint64_t)n, E = p->E;
  uint64_t T = top_of(bits0, nb, E, c);
  if (T >= (uint64_t)p->S) return PIPE_NOFIT;
  if (!nb) { memcpy(out, in, n * sizeof(limb)); return n; }
  uint64_t g0 = p->g; p->g += nb;
  uint64_t job = p->jobs + 1;
  stage_t *s0 = &p->st[0], *s1 = p->S > 1 ? &p->st[1] : 0;
  uint64_t t0 = ticks(), tw = 0, tl = 0;
  if (T >= 1) post(p, in, out, n, nb, g0, 0); else p->jobs++;   // (job numbers stay in step either way)
  limb Y[MAXC + 2], Z[MAXPN + 8], Z1p[MAXPN], Tlo[MAXC], S1[MAXC];
  int haveZ1 = 0; uint64_t mt0[2] = {0, 0};
  load_chunk(Y, in, n, 0, c);
  for (uint64_t b = 0; b < nb; b++) {
    uint64_t g = g0 + b, ta = top_of(bits0, b, E, c);
    int slot = (int)(g & (NSLOT - 1));
    STRESS();
    limb v = Y[c];
    if (p->hook) { size_t xn = (size_t)c; while (xn && !Y[xn - 1]) xn--; p->hook(p->hookctx, Y, xn, (unsigned)c); }   // X_0 = x mod B
    if (s1) prefetchw_lines(s0->up.m[slot], p->nlu);   // bring output slot into L1D Modified in parallel with leafc!
    if (p->pf && s1 && ta >= 1) prefetch_lines(s1->down.m[slot], nld);
    uint64_t l0 = BTICKS();
    int folded = leafc_v(Z, Y, v, c, pn);           // Z = H^(64c)(Y mod B) + v P in one leaf (v <= 3)
    if (!folded) leafc(Z, Y, c, pn);                // H^(64c)(Y mod B) < P, pn limbs (written directly into Z!)
    tl += BTICKS() - l0;
    Z[pn] = 0;
    if (v && !folded) {
      if (__builtin_expect(v <= 3, 1)) mpn_add_n(Z, Z, p->P_mul[v], pn + 1);
      else Z[pn] = mpn_addmul_1(Z, p->P, pn, v);
    }
    if (s1) {                                       // Z div B goes to chunk 1
      put_data(s0->up.m[slot], Z + c, nu);
      FENCE_REL(); put_seq(s0->up.m[slot], p->nlu, g);
    } else for (int i = c; i <= pn; i++) CHECK(Z[i] == 0, "lost chunk 1");
    // Y(b+1) = Z mod B + Pi_1(b)[0]
    if (mode == 0 && ta >= 1 && !(b == 0 && p->local0)) {
      uint64_t w0 = BTICKS();
      msg_hold(mt0);
      wait2(s1->down.m[slot], nld, 0, 0, g);
      msg_seen(mt0);
      tw += BTICKS() - w0;
      Y[c] = mpn_add_n(Y, Z, s1->down.m[slot]->d, c); // direct single-pass add from mailbox into Y!
    } else {
      memcpy(Y, Z, c * sizeof(limb)); Y[c] = 0;
      if (mode == 1 && haveZ1) { pmullo_p(p, Tlo, Z1p, nu); addto(Y, c + 1, Tlo, c); }
      if (mode == 3) { if (haveZ1) pmullo_p(p, Tlo, Z1p, nu); else memset(Tlo, 0, c * sizeof(limb)); }
      if (ta >= 1) {
        if (b == 0 && p->local0) { limb R1[MAXC + 2]; load_chunk(R1, in, n, 1, c); pmullo_p(p, S1, R1, c); }
        else {
          uint64_t w0 = BTICKS();
          msg_hold(mt0);
          if (mode == 4 && b >= 1) wait2(s1->down.m[slot], nld, p->s1b.down.m[slot], nld, g);
          else wait2(s1->down.m[slot], nld, 0, 0, g);
          msg_seen(mt0);
          tw += BTICKS() - w0;
          if (mode == 3) {
            mpn_add_n(S1, s1->down.m[slot]->d, Tlo, c);
            addto(Y, c + 1, S1, c);
          } else {
            addto(Y, c + 1, s1->down.m[slot]->d, c);
            if (mode == 4 && b >= 1) addto(Y, c + 1, p->s1b.down.m[slot]->d, c);
          }
        }
        if (b == 0 && p->local0) {
          if (mode == 3) mpn_add_n(S1, S1, Tlo, c);
          addto(Y, c + 1, S1, c);
        }
      }
      if (mode >= 1 && mode <= 3) { memcpy(Z1p, Z + c, nu * sizeof(limb)); haveZ1 = 1; }
    }
  }
  // parallel unload: every stage wrote its own low c limbs and published its top limb Y_j[c]; apply carries in L1D!
  size_t L = (size_t)(T + 1) * c + 1;
  memcpy(out, Y, c * sizeof(limb));
  out[L - 1] = 0;
  if (T >= 1) {
    uint64_t w0 = ticks();
    for (;;) {
      int ok = 1;
      for (uint64_t j = 1; j <= T; j++) ok &= SEQ_LD(&p->st[j].done.seq) == job;
      if (ok) break;
      relax();
    }
    FENCE_ACQ();
    tw += ticks() - w0;
    if (Y[c]) { limb e0 = Y[c]; add_at(out, L, (size_t)c, &e0, 1); }
    for (uint64_t j = 1; j <= T; j++) if (p->st[j].done.hi) { limb e = p->st[j].done.hi; add_at(out, L, (size_t)(j + 1) * c, &e, 1); }
  } else {
    CHECK(Y[c] == 0, "lost top limb");
    if (mode >= 1 && haveZ1) for (int i = 0; i < nu; i++) CHECK(Z1p[i] == 0, "lost last overflow");
  }
  CHECK(out[L - 1] == 0, "result exceeds its bound");
  SADD(s0->stat.node, ticks() - t0); SADD(s0->stat.wait, tw); SADD(s0->stat.leaf, tl); SADD(s0->stat.nodes, 1); SADD(s0->stat.blocks, nb);
  size_t r = L - 1;
  while (r && !out[r - 1]) r--;
  return r;
}

// ---- setup ---------------------------------------------------------------------------------------
// folded top stages: chunks below F alone; from F groups of G chunks, from F2 (if F2 > F) groups of G2. Returns the
// number of threads (stage 0 included) and, if lead is given, lead[j] = the end of chunk j's group if it leads one,
// 1 if it is a single stage, 0 if another thread owns it
int pipe_fold(int S, int F, int G, int F2, int G2, int *lead) {
  int nt = 1;
  if (lead) lead[0] = 1;
  for (int j = 1; j < S; ) {
    int g = j < F || F < 2 || G < 1 ? 1 : (F2 > F && j >= F2 ? G2 : G);
    if (g < 1) g = 1;
    if (g > GMAXF) g = GMAXF;
    if (j + g > S) g = S - j;
    if (lead) { lead[j] = g > 1 ? j + g : 1; for (int k = 1; k < g; k++) lead[j + k] = 0; }
    nt++; j += g;
  }
  return nt;
}
pipe_t *pipe_new(int S, int c, int mode, const int *cpus) { return pipe_new_fold(S, c, mode, cpus, S, 1, 0, 0); }
pipe_t *pipe_new_fold(int S, int c, int mode, const int *cpus, int F, int G, int F2, int G2) {
  if (c < 1 || c > MAXC || S < 1) return 0;
  if (F < 2 && F < S) F = 2;                                // chunk 1 (the split modes) is never folded
  ll2_init(); REC_INIT();
  pipe_t *p = aligned_alloc(128, (sizeof(pipe_t) + 127) / 128 * 128);
  memset(p, 0, sizeof *p);
  p->S = S; p->c = c; p->mode = mode; p->local0 = 1; p->kern = 0;    /* GMP: faster than the unrolled kernel on Graviton4 (LOG, session 1) */
  mpz_t t; mpz_init(t); mpz_ui_pow_ui(t, 3, 64 * (unsigned long)c);
  p->pn = (int)mpz_size(t); memcpy(p->P, mpz_limbs_read(t), p->pn * sizeof(limb)); mpz_clear(t);
  memcpy(p->P_mul[1], p->P, p->pn * sizeof(limb));
  p->P_mul[2][p->pn] = mpn_add_n(p->P_mul[2], p->P, p->P, p->pn);
  p->P_mul[3][p->pn] = mpn_add_n(p->P_mul[3], p->P_mul[2], p->P, p->pn) + p->P_mul[2][p->pn];
#ifdef __AVX512IFMA__
  ifma_p_init(&p->ifma_p, p->P, p->pn);
#endif
  p->nu = p->pn + 1 - c;
  p->nld = (c + DPL - 1) / DPL; p->nlu = (p->nu + DPL - 1) / DPL;
  p->nl1b = (c + p->nu + DPL - 1) / DPL;
  if (mode == 4 && p->nl1b > MAXL) { fprintf(stderr, "pipe mode 4: c + nu exceeds MAXL\n"); free(p); return 0; }
  p->E = (uint64_t)(64.0 * c * 0.58496250072115619) + 1;    // > 64c log2(1.5), which is irrational
  p->g = 16;                                                // slots start at sequence 0: never a live block
  if (getenv("PIPE_FAULT")) p->fault_job = strtoull(getenv("PIPE_FAULT"), 0, 10);
  { struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); uint64_t k0 = ticks();
    do clock_gettime(CLOCK_MONOTONIC, &b); while ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec) < 2e7);
    p->hz = (ticks() - k0) / ((b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9); }
  p->idle = (uint64_t)(200e-6 * p->hz);                    // spin at most 200 us between nodes, then nap
  p->st = aligned_alloc(128, S * sizeof(stage_t));
  memset(p->st, 0, S * sizeof(stage_t));
  int *lead = malloc((S + 1) * sizeof(int)); pipe_fold(S, F, G, F2, G2, lead);
  for (int j = 0; j < S; j++) { p->st[j].j = j; p->st[j].p = p; p->st[j].cpu = j && cpus ? cpus[j - 1] : -1; p->st[j].g1 = lead[j] > 1 ? lead[j] : j + 1; }
  for (int j = 1; j < S; j++) if (lead[j]) { pthread_create(&p->st[j].th, 0, stage_main, &p->st[j]); p->st[j].has_th = 1; }
  if (mode == 4 && S > 1) {
    p->s1b.p = p; p->s1b.cpu = cpus ? cpus[S - 1] : -1;
    pthread_create(&p->s1b.th, 0, stage1b_main, p);
    p->s1b.has_th = 1;
  }
  free(lead);
  return p;
}
void pipe_set_idle(pipe_t *p, double us) { p->idle = (uint64_t)(us * 1e-6 * p->hz); }
void pipe_set_local0(pipe_t *p, int on) { p->local0 = on; }
void pipe_set_kernel(pipe_t *p, int k) { p->kern = k; }
void pipe_set_prefetch(pipe_t *p, int pf) { p->pf = pf; }
void pipe_set_early(pipe_t *p, int on) { p->early = on; }
void pipe_set_msg(pipe_t *p, int m) { (void)p; MSGF = m & 1; MSGT = (m >> 1) & 1; }
void pipe_set_leafhook(pipe_t *p, pipe_leafhook_t fn, void *ctx) { p->hook = fn; p->hookctx = ctx; }
// times (seconds per call) of the stage product (c+1) x pn, the mode-2 product nu x pn and stage 0's short product,
// with kernel kern; returns the number of mismatches against GMP over random and all-ones operands
// the pipeline's leaf against ll2_A on random, all-ones and short inputs; returns mismatches, *t = seconds per call
int pipe_leaf_bench(int c, double *t) {
  ll2_init(); REC_INIT();
  mpz_t z; mpz_init(z); mpz_ui_pow_ui(z, 3, 64 * (unsigned long)c); int pn = (int)mpz_size(z); mpz_clear(z);
  limb X[MAXC + 2], O[MAXPN + 8], R[LL2_MAXN]; uint64_t x = 0x2545f4914f6cdd1dull; int bad = 0;
  for (int it = 0; it < 20000; it++) {
    for (int i = 0; i < c; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; X[i] = it % 5 == 0 ? ~0ull : x; }
    if (it % 7 == 1) for (int i = c / 2; i < c; i++) X[i] = 0;
    if (it % 11 == 2) memset(X, 0, c * sizeof(limb));
    leafc(O, X, c, pn);
    size_t rn = ll2_A(R, X, c, c);
    for (int i = (int)rn; i < pn; i++) R[i] = 0;
    bad += memcmp(O, R, pn * sizeof(limb)) != 0;
    limb vt = (limb)(it % 4), Ov[MAXPN + 8];          // the folded top limb: H^(64c)(X + v B) = ll2_A(X) + v P
    if (vt && leafc_v(Ov, X, vt, c, pn)) {
      mpz_t P3; mpz_init(P3); mpz_ui_pow_ui(P3, 3, 64 * (unsigned long)c);
      limb Pv[MAXPN + 2] = {0}; memcpy(Pv, mpz_limbs_read(P3), mpz_size(P3) * sizeof(limb)); mpz_clear(P3);
      limb cy = mpn_addmul_1(R, Pv, pn, vt);
      bad += cy != 0 || memcmp(Ov, R, pn * sizeof(limb)) != 0;
    }
  }
  struct timespec q0, q1; long it = 200000;
  clock_gettime(CLOCK_MONOTONIC, &q0);
  for (long i = 0; i < it; i++) { X[0] += i; leafc(O, X, c, pn); __asm__ volatile("" ::: "memory"); }
  clock_gettime(CLOCK_MONOTONIC, &q1);
  *t = ((q1.tv_sec - q0.tv_sec) + (q1.tv_nsec - q0.tv_nsec) * 1e-9) / it;
  return bad;
}
// column slices against GMP: the whole product rebuilt from slices of width w (sum of shifted pieces); returns
// mismatches; *ns_mac = ns per multiply-accumulate over the whole q x P product (one thread)
int pipe_slice_bench(size_t an, size_t bn, size_t w, double *ns_mac) {
  limb *a = malloc(an * 8), *b = malloc(bn * 8), *z = malloc((an + bn) * 8), *y = calloc(an + bn + 8, 8), *r = malloc((w + 64) * 8);   /* test widths up to w + 30 */
  uint64_t x = 0x853c49e6748fea9bull; int bad = 0;
  for (int it = 0; it < 6; it++) {
    for (size_t i = 0; i < an; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; a[i] = it == 1 ? ~0ull : x; }
    for (size_t i = 0; i < bn; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b[i] = it == 1 ? ~0ull : x; }
    if (an >= bn) mpn_mul(z, a, an, b, bn); else mpn_mul(z, b, bn, a, an);
    memset(y, 0, (an + bn + 8) * 8);
    size_t K = an + bn - 1, ww = it < 3 ? w : 1 + (size_t)it * 5;
    for (size_t k0 = 0; k0 < K; k0 += ww) {
      size_t k1 = k0 + ww < K ? k0 + ww : K;
      colslice(r, a, an, b, bn, k0, k1);
      mpn_add(y + k0, y + k0, an + bn + 8 - k0, r, k1 - k0 + 3);
    }
    bad += mpn_cmp(y, z, an + bn) != 0 || y[an + bn] != 0;
  }
  struct timespec q0, q1; long reps = 0; size_t K = an + bn - 1;
  clock_gettime(CLOCK_MONOTONIC, &q0);
  do { for (size_t k0 = 0; k0 < K; k0 += w) colslice(r, a, an, b, bn, k0, k0 + w < K ? k0 + w : K); reps++; __asm__ volatile("" ::: "memory");
       clock_gettime(CLOCK_MONOTONIC, &q1); } while ((q1.tv_sec - q0.tv_sec) + (q1.tv_nsec - q0.tv_nsec) * 1e-9 < 0.3);
  *ns_mac = ((q1.tv_sec - q0.tv_sec) + (q1.tv_nsec - q0.tv_nsec) * 1e-9) / reps / ((double)an * bn) * 1e9;
  free(a); free(b); free(z); free(y); free(r);
  return bad;
}
int pipe_kernel_bench(int c, int kern, double *tfull, double *tz1, double *tlo) {
  mpz_t t; mpz_init(t); mpz_ui_pow_ui(t, 3, 64 * (unsigned long)c);
  int pn = (int)mpz_size(t), nu = pn + 1 - c, bad = 0; limb P[MAXPN]; memcpy(P, mpz_limbs_read(t), pn * sizeof(limb)); mpz_clear(t);
  limb a[MAXC + 2], r1[2 * MAXPN + 4], r2[2 * MAXPN + 4]; uint64_t x = 0x9e3779b97f4a7c15ull;
  for (int it = 0; it < 4000; it++) {
    for (int i = 0; i <= c; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; a[i] = it % 4 == 0 ? ~0ull : it % 4 == 1 ? (i == c ? 3 : ~0ull) : x; }
    pmul(kern, r1, a, c + 1, P, pn, c); mpn_mul(r2, P, pn, a, c + 1); bad += memcmp(r1, r2, (c + 1 + pn) * sizeof(limb)) != 0;
    pmul(kern, r1, a, nu, P, pn, c); mpn_mul(r2, P, pn, a, nu); bad += memcmp(r1, r2, (nu + pn) * sizeof(limb)) != 0;
    pmullo(kern, r1, a, nu, P, c); mpn_mul(r2, P, pn, a, nu); bad += memcmp(r1, r2, c * sizeof(limb)) != 0;
    pmullo(kern, r1, a, c, P, c); mpn_mul(r2, P, pn, a, c); bad += memcmp(r1, r2, c * sizeof(limb)) != 0;
  }
  struct timespec q0, q1; long it = 200000;
  #define TIMEIT(dst, stmt) do { clock_gettime(CLOCK_MONOTONIC, &q0); for (long i_ = 0; i_ < it; i_++) { a[0] += i_; stmt; __asm__ volatile("" ::: "memory"); } \
    clock_gettime(CLOCK_MONOTONIC, &q1); *dst = ((q1.tv_sec - q0.tv_sec) + (q1.tv_nsec - q0.tv_nsec) * 1e-9) / it; } while (0)
  TIMEIT(tfull, pmul(kern, r1, a, c + 1, P, pn, c));
  TIMEIT(tz1, pmul(kern, r1, a, nu, P, pn, c));
  TIMEIT(tlo, pmullo(kern, r1, a, nu, P, c));
  return bad;
}
void pipe_free(pipe_t *p) {
  if (!p) return;
  post(p, 0, 0, 0, 0, 0, 1);
  for (int j = 1; j < p->S; j++) if (p->st[j].has_th) pthread_join(p->st[j].th, 0);
  if (p->s1b.has_th) pthread_join(p->s1b.th, 0);
  free(p->st); free(p);
}
void pipe_stats(pipe_t *p, pipe_stage_stat_t *st, int S) {
  for (int j = 0; j < S && j < p->S; j++) {
    stat_t *s = &p->st[j].stat;
    uint64_t node = atomic_load_explicit(&s->node, memory_order_relaxed), wait = atomic_load_explicit(&s->wait, memory_order_relaxed);
    st[j].busy = (double)(node - wait) / p->hz; st[j].wait = wait / p->hz; st[j].leaf = atomic_load_explicit(&s->leaf, memory_order_relaxed) / p->hz;
    st[j].nodes = (double)atomic_load_explicit(&s->nodes, memory_order_relaxed); st[j].blocks = (double)atomic_load_explicit(&s->blocks, memory_order_relaxed);
    st[j].idle = atomic_load_explicit(&s->idle, memory_order_relaxed) / p->hz; st[j].nap = atomic_load_explicit(&s->nap, memory_order_relaxed) / p->hz;
  }
}
void pipe_stats_reset(pipe_t *p) {   // call between nodes only
  for (int j = 0; j < p->S; j++) { stat_t *s = &p->st[j].stat; atomic_store(&s->node, 0); atomic_store(&s->wait, 0); atomic_store(&s->leaf, 0);
    atomic_store(&s->nodes, 0); atomic_store(&s->blocks, 0); atomic_store(&s->idle, 0); atomic_store(&s->nap, 0); }
}
