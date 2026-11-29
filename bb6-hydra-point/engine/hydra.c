// hydra.c (v2): exact H^N(x), H(n) = floor(3n/2), on raw limb arrays (no mpz size cap).
//   H^k(2^k q + r) = 3^k q + H^k(r)   and   H^k = H^(k-j) o H^j
// Every step count above the leaf is a multiple of 64, so every split is a limb boundary (no shifts).
//   A(x, K):  K*64 steps on any x:      x = [r | q],  out = q * 3^(64K) + B(r, K)
//   B(r, K):  r < 2^(64K):              out = A(A(r, K1), K - K1)
// Depths whose K >= PARK run the product q*3^(64K) on that depth's worker thread while the main thread
// recurses into B(r, K); each depth has one node in flight at a time, so one worker per depth.
// Products with 3^(64K) use a transform of 3^(64K) computed once per K (fftp/hp_mul.c) when K >= PREK and the
// cached transforms fit in PREMB megabytes. Powers and transforms are built bottom-up by a background thread.
// Leaves (K <= LEAFK) use a TB-bit table: x = (x >> TB) * 3^TB + T[x mod 2^TB].
// Truncated mode (-b L): out = H^N(x) mod 2^(64L), using H^k(x) mod 2^j = H^k(x mod 2^(k+j)) mod 2^j.
//
// LOWLEVEL kernels (fftp/hp_team.c, fftp/ll_kern2.h): team products at the mid depths (-T threads, -TL/-TH K range),
// 40-step bottom kernel for K <= LLK (-L).
//
// usage: hydra [-n N | E] [-x X] [-o FILE] [-b LIMBS] [-t THREADS] [-p PARK] [-l LEAFK] [-a ALPHA] [-w WTHREADS]
//              [-k PREK] [-m PREMB] [-s SPINK] [-L LLK] [-T TEAM] [-TL K] [-TH K] [-v]
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <flint/thread_pool.h>
#include <flint/thread_support.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <dirent.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <x86intrin.h>
static inline uint64_t ticks(void) { return __rdtsc(); }
static inline void cpu_relax(void) { _mm_pause(); }
#else
static inline uint64_t ticks(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static inline void cpu_relax(void) { __asm__ volatile("yield"); }
#endif
#include "hp_mul.h"
#include "hp_pbp.h"
#include "hp_rfft.h"
#include "ooc.h"
#include "resid.h"
#include "hp_team.h"      // LOWLEVEL: spin-team split of hp_mul_precomp (fftp/hp_team.c)
#include "cert.h"         // BREAKTHROUGH: run certificate (breakthrough/cert), -Z threads
#include "ll_kern2.h"     // LOWLEVEL: 40-step-pass bottom kernel for K <= LLK (fftp/ll_kern2.h)
#include "pipe.h"        // PIPE: pipeline bottom for nodes of K <= PIPEK (fftp/pipe.c, speed/DESIGN.md)
#ifdef USE_CUDA
#include "gpu_ntt.h"      // GPU offload (make USE_CUDA=1, or USE_CUDA_STUB=1 for the CPU stand-in cuda/gpu_ntt_stub.c)
void ooc_gpu_stats(unsigned long *nbhat, unsigned long *nmul, unsigned long *ncpu, unsigned long *nonline);   // ooc/ooc_pbp.c (OOC_GPU=1)
#endif

typedef mp_limb_t limb;
typedef unsigned __int128 u128;
#define MAXD 64
#define TB 16
#define TMASK ((1u << TB) - 1)
#define LOG2_3 1.5849625007211562
#define LOG2_15 0.5849625007211562

static uint64_t LEAFK = 1, PARK = 32, WTH = 8, PREK = 512, SPINK = 1u << 16, WTHK = 8192;
static int PIN = 1, SYNCPOW = 0, ALLPOW = 0; static uint64_t ADDBENCH;
static cert_t *CERT; static int CERTTH;   // -Z n: log every leaf input to n checker threads, check the run at the end
// segment form of the certificate (-Z with -b and disk depths): on the right edge of the truncated run, every first
// child is computed whole (bl 0), and so is the last piece at the first RAM depth; each such whole number ends a
// segment that is certified on its own from the low limbs of the one before (dlevel.c, dcert_*)
static int SEG; static uint64_t CERT_P[CERT_NP]; static int HAVE_CERTP;
static int DD;
static int SM, SMSTRESS;                        // -SM 1: sums instead of adds above the pipeline (sums.c); -SMS 1: stress
static uint64_t LLK = 16;                  // nodes with K <= LLK (no truncation) run ll2_A
static int RESERVE = 8;                    // cores kept free of spinning threads (-R)
static int TEAM = 6; static uint64_t TEAMLO = 512, TEAMHI = 8192;   // team products at TEAMLO <= K <= TEAMHI
static ll_team_t *TEAMS[MAXD];
static uint64_t PROFK = 256;          // per-depth timers only at K >= PROFK (rdtsc costs ~10 ns)
static size_t RELEASE = 1u << 22;     // free a thread's FFT scratch after products of at least this many limbs
static double ALPHA = 0.5, PREMB = 32768;
// PIPE (-PK K): B(r, K) of every untruncated node with K <= PIPEK (a multiple of PIPEC) runs on a pipeline of PIPES
// pinned stage threads (the main thread is stage 0). Splits above PIPEK are rounded to multiples of PIPEU (default
// PIPEC) and the remainder K mod PIPEU runs first on the initial value. -PA: the whole node (q too) when it fits.
static uint64_t PIPEK = 0, PIPEU = 0; static int PIPEC = 16, PIPEM = 0, PIPES = 0, PIPEA = 0, PIPEFIRST = 1;
static pipe_t *PIPE; static size_t PSLACK = 8; static uint64_t PIPEPROF; static int PIN_B;   // -PT K: time the old B(r, K) at the nodes a pipeline would take
static uint64_t CYC_PIPE[64], NPIPE[64]; static int HASW[64];
static int TEAMF, TEAMFS;    // -TF n s: teams of s threads at the n smallest-K team depths (their helpers spin ~ms, no naps)
static unsigned long PNP; static uint64_t PNK, PNK_LO;   // -PN np K [-PNL Kmin]: cached transforms of 3^(64k), PNK_LO <= k <= K, with >= np primes (team/pool latency)
static double POWWAIT, T_START, T_JOIN; static long NPOWWAIT;   // -v: main waiting for powers, recursion start, final join
static int PGF, PGG = 1, PGF2, PGG2 = 1;   // -PG F G [F2 G2]: fold the top stages (pipe_new_fold): chunks from F in groups of G per thread
static int UNPINW;           // -UW 1: workers that do not spin (K >= SPINK) get no core of their own: they float on the free set
static uint64_t TKK; static int TKS;   // -TK K s: teams at K >= K have at most s threads (s >= 2)
static int PIPEEARLY;        // -PE 1: stages send piece [0] before the rest of their product (pipe_set_early)
static double PIPEIDLE = -1; // -PI us: stages spin this long between nodes before napping (default: pipe.c's 200)
static int VERB = 0, TH = 1;
static int PIPEHT, EXCLSIB;  // -PH: pipeline stages on SMT sibling pairs (two per core); -PH2: stage 1 on main's sibling; -PX: pinned threads get whole cores
                             // (their SMT siblings stay out of the free set; FLINT's pool and OpenMP's on the free set only)
static int BLOCK;            // -BL: nobody spins: every wait naps at once and every worker is woken by futex (implies -s 0)
static size_t PBPK = 0;      // -PBP LIMBS: Prime-by-Prime Online-CRT multiply for uncached products >= PBPK output limbs (~1x scratch vs FLINT 11.4x)
static uint64_t RFFTK = 0, RFFTK_LO = 64;   // -RF K [-RFL Kmin]: Float64 RFFT precomputed multiply for depths with RFFTK_LO <= K <= RFFTK (single-thread, frees pinned team cores)
// GPU (-GPU Kmin, -GPU_VRAM GB; builds with USE_CUDA only): cached 3-prime transforms of 3^(64K) for K >= GPU_KMIN, and
// uncached products of at least GPU_KMIN output limbs, on the GPU; anything it declines runs on the CPU as before
static uint64_t GPU_KMIN; static double GPU_VRAM_GB = -1;
#ifdef USE_CUDA
static int GPU_ON; static double GPU_VRAM_CAP, GPU_VRAM_USED, GPU_PRE_BYTES; static int GPU_NPRE, GPU_NPRE_VRAM;
static _Atomic unsigned long GPU_NDECL;          // products the GPU declined (they ran on the CPU)
#endif
static uint32_t TAB[1u << TB];
static limb TC;                                  // 3^TB

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void *xalloc(size_t limbs) {               // cache-line aligned (M3's adds split buffers at line boundaries)
  void *p = aligned_alloc(64, (limbs * sizeof(limb) + 64 + 63) & ~(size_t)63);
  if (!p) { fprintf(stderr, "out of memory (%zu limbs)\n", limbs); exit(1); }
  return p;
}
static size_t norm(const limb *x, size_t n) { while (n && !x[n - 1]) n--; return n; }

// ---- products --------------------------------------------------------------------------------
static void mul(limb *z, const limb *a, size_t an, const limb *b, size_t bn) {   // z = a*b, an+bn limbs
  if (an < bn) { const limb *t = a; a = b; b = t; size_t s = an; an = bn; bn = s; }
#ifdef USE_CUDA
  if (GPU_ON && bn && an + bn >= GPU_KMIN) {
    if (gpu_ntt_mul(z, a, an, b, bn)) return;
    atomic_fetch_add_explicit(&GPU_NDECL, 1, memory_order_relaxed);
  }
#endif
  if (PBPK && an + bn >= PBPK) {
    int pth = flint_get_num_threads();
    if (pth > (int)WTH && WTH >= 1) pth = (int)WTH;
    if (hp_pbp_mul(z, a, an, b, bn, pth)) return;
  }
  flint_mpn_mul(z, a, an, b, bn);
}
// x[0..*xn) += y[0..yn), result normalized; x has room for max(*xn, yn) + 1 limbs.
// Above PADD limbs the add is split over FLINT's thread pool (chunk sums, then a serial carry fix-up).
static size_t PADD = 1u << 17;   // PIPE lane: 2^16 sent ~85 K-limb adds to the thread pool, slower (LOG session 4)
typedef struct { limb *x; const limb *a, *b; size_t an, bn, lo, hi; limb c; } addjob_t;
static void addjob(void *v) {          // x[lo,hi) = a[lo,hi) + b[lo,hi) (missing limbs are 0); c = carry out
  addjob_t *j = v; size_t lo = j->lo, hi = j->hi, m = hi;
  size_t na = j->an > lo ? (j->an < hi ? j->an : hi) - lo : 0, nb = j->bn > lo ? (j->bn < hi ? j->bn : hi) - lo : 0;
  limb c = 0;
  if (na >= nb) { c = nb ? mpn_add(j->x + lo, j->a + lo, na, j->b + lo, nb) : (memmove(j->x + lo, j->a + lo, na * 8), 0); m = lo + na; }
  else { c = na ? mpn_add(j->x + lo, j->b + lo, nb, j->a + lo, na) : (memmove(j->x + lo, j->b + lo, nb * 8), 0); m = lo + nb; }
  if (m < hi) { memset(j->x + m, 0, (hi - m) * 8); if (c) { j->x[m] = 1; c = 0; } }
  j->c = c;
}
static void add_into(limb *x, size_t *xn, const limb *y, size_t yn) {
  size_t n = *xn;
  if (!yn) return;
  if (!n) { memcpy(x, y, yn * sizeof(limb)); *xn = yn; return; }
  size_t tot = n > yn ? n : yn;
  if (tot >= PADD) {
    int keep = flint_get_num_threads() - 1;         // the main thread runs with 0 FLINT workers; lift it for the add
    _flint_set_num_workers(TH > 1 ? TH - 1 : 0);
    thread_pool_handle *h; slong nh = flint_request_threads(&h, 16);
    _flint_set_num_workers(keep);
    if (nh > 0) {
      addjob_t J[17]; size_t nj = nh + 1, ch = (tot + nj - 1) / nj;
      for (size_t i = 0; i < nj; i++) { J[i].x = x; J[i].a = x; J[i].an = n; J[i].b = y; J[i].bn = yn; J[i].lo = i * ch < tot ? i * ch : tot; J[i].hi = (i + 1) * ch < tot ? (i + 1) * ch : tot; }
      for (slong i = 0; i < nh; i++) thread_pool_wake(global_thread_pool, h[i], 0, addjob, &J[i + 1]);
      addjob(&J[0]);
      for (slong i = 0; i < nh; i++) thread_pool_wait(global_thread_pool, h[i]);
      flint_give_back_threads(h, nh);
      limb c = 0;
      for (size_t i = 0; i < nj; i++) {
        if (c && J[i].hi > J[i].lo) c = mpn_add_1(x + J[i].lo, x + J[i].lo, J[i].hi - J[i].lo, 1);
        c += J[i].c;
      }
      x[tot] = c; *xn = tot + (c != 0);
      return;
    }
  }
  limb c;
  if (yn >= n) { c = mpn_add(x, y, yn, x, n); n = yn; } else c = mpn_add(x, x, n, y, yn);
  x[n] = c; *xn = n + (c != 0);
}

// ---- powers of three and their transforms, per depth -------------------------------------------
struct dnum_s;
typedef struct { uint64_t K; limb *p; size_t n; hp_precomp_t *pre; hp_rfft_t *rfft; _Atomic int ready; int needed; int d; struct dnum_s *dp; uint64_t pres; size_t plen; int pfull;
#ifdef USE_CUDA
                 gpu_precomp_t *gpre; size_t gamax;   // -GPU: the cached GPU transform of 3^(64K) (inputs up to gamax limbs)
#endif
               } pw_t;
static int DD_; static struct dnum_s *dpow3(uint64_t K);
static uint64_t PRIME; static resid_t RC;           // residue checks mod a random 61-bit prime (-Q)
static uint64_t CHKMIN = 1u << 14;                  // RAM products of at least this many output limbs are checked
static _Atomic uint64_t NCHK; static int FAULT_D = -1;
static pw_t PW[MAXD][256]; static int NPW[MAXD];
static uint64_t KMAX[MAXD], KMIN[MAXD]; static int DEPTH;   // deepest depth used
static int is_leaf(uint64_t K) { return K <= LEAFK; }
static uint64_t split(uint64_t K) {
  if (PIPEK && K > PIPEK && K / PIPEU >= 2) {   // above the pipeline: the second child is a multiple of PIPEU, the first takes
    uint64_t j = K / PIPEU, a = (uint64_t)(j * ALPHA);   // K mod PIPEU too, so the remainder runs down the leftmost path
    return (a < 1 ? 1 : a >= j ? j - 1 : a) * PIPEU + K % PIPEU;   // to one bottom node, which takes the old path
  }
  uint64_t a = (uint64_t)(K * ALPHA); return a < 1 ? 1 : a >= K ? K - 1 : a;
}

static void plan(int d, uint64_t K) {
  if (d >= MAXD) { fprintf(stderr, "too deep\n"); exit(1); }
  for (int i = 0; i < NPW[d]; i++) if (PW[d][i].K == K) return;
  if (NPW[d] == 256) { fprintf(stderr, "too many sizes at depth %d\n", d); exit(1); }
  PW[d][NPW[d]].d = d; PW[d][NPW[d]++].K = K;
  if (!KMIN[d] || K < KMIN[d]) KMIN[d] = K;
  if (K > KMAX[d]) KMAX[d] = K;
  if (d > DEPTH) DEPTH = d;
  if (is_leaf(K)) return;
  uint64_t k1 = split(K);
  plan(d + 1, k1); plan(d + 1, K - k1);
}
// which (depth, K) slots ever see an input longer than K limbs (only those need 3^(64K)); input sizes from
// bits(H^j(x)) <= bits(x) + j*log2(1.5) + 1, walked with memoization on (depth, K, input limbs)
static pw_t *slot(int d, uint64_t K) { for (int i = 0; i < NPW[d]; i++) if (PW[d][i].K == K) return &PW[d][i]; return 0; }
typedef struct { int d; uint64_t K; uint64_t n, bl; int e; } seen_t;
static seen_t SEEN[1 << 16]; static int NSEEN;
// Also records, per slot, how many low limbs of 3^(64K) any use needs (truncated nodes use only bl limbs): disk
// powers are stored that short. Mirrors A()'s truncation, treating near-full cases as full (the walk only has upper
// bounds on input sizes); the engine stops if a use ever needs more than was stored.
static uint64_t mark(int d, uint64_t K, uint64_t nbits, uint64_t bl, int e) {        // returns an upper bound on output bits
  // e: the node is on the right edge of the run (path r1...1); with SEG its first child, and at the first RAM depth
  // its second child too, are whole (mirrors dB)
  uint64_t n = (nbits + 63) / 64;
  if (bl) { if (n > K + bl) n = K + bl; if (bl + 8 >= n + (uint64_t)(K * LOG2_15) + 2) bl = 0; }
  for (int i = 0; i < NSEEN; i++) if (SEEN[i].d == d && SEEN[i].K == K && SEEN[i].n == n && SEEN[i].bl == bl && SEEN[i].e == e) goto out;
  if (NSEEN < (1 << 16)) { SEEN[NSEEN].d = d; SEEN[NSEEN].K = K; SEEN[NSEEN].n = n; SEEN[NSEEN].bl = bl; SEEN[NSEEN].e = e; NSEEN++; }
  if (n > K) { pw_t *s = slot(d, K); s->needed = 1; if (!bl) s->pfull = 1; else if (bl > s->plen) s->plen = bl; }
  if (!is_leaf(K)) {
    uint64_t k1 = split(K), rb = n > K ? 64 * K : n * 64;
    if (SM && n > K && !bl) rb += 8;          // -SM: a sum of cut addends exceeds the true r by < 2^(64K) (#addends - 1)
    int seg = SEG && bl && e, last = seg && d + 1 >= DD;
    uint64_t m = mark(d + 1, k1, rb, seg ? 0 : bl ? bl + (K - k1) : 0, 0);
    if (last) { uint64_t c = 64 * (K - k1 + bl); mark(d + 1, K - k1, m < c ? m : c, 0, 0); }
    else mark(d + 1, K - k1, m, bl, e);
  }
out:;
  uint64_t ob = n * 64 + (uint64_t)(K * 64 * LOG2_15) + 2;
  return bl && ob > 64 * bl ? 64 * bl : ob;
}
// 3^(64K) as limbs, memoized by K
typedef struct { uint64_t K; limb *p; size_t n; hp_precomp_t *pre; hp_rfft_t *rfft;
#ifdef USE_CUDA
                 gpu_precomp_t *gpre; size_t gamax;
#endif
               } pc_t;
static pc_t POW[4096]; static int NPOW;
static double PRE_BYTES;
static pc_t *pow3(uint64_t K) {            // 3^(64K) by squaring from 3^(64*floor(K/2))
  for (int i = 0; i < NPOW; i++) if (POW[i].K == K) return &POW[i];
  size_t cap = (size_t)(K * LOG2_3) + 3;
  limb *p = xalloc(cap); size_t n;
  if (K == 1) { mpz_t t; mpz_init(t); mpz_ui_pow_ui(t, 3, 64); n = mpz_size(t); mpn_copyi(p, mpz_limbs_read(t), n); mpz_clear(t); }
  else {
    pc_t *h = pow3(K / 2);
    mul(p, h->p, h->n, h->p, h->n); n = norm(p, 2 * h->n);
    if (K & 1) { pc_t *o = pow3(1); limb *t = xalloc(n + o->n); mul(t, p, n, o->p, o->n); n = norm(t, n + o->n); mpn_copyi(p, t, n); free(t); }
  }
  if (NPOW == 4096) { fprintf(stderr, "pow cache full\n"); exit(1); }
  pc_t *e = &POW[NPOW++]; memset(e, 0, sizeof *e); e->K = K; e->p = p; e->n = n;
  return e;
}
static int cmpK(const void *a, const void *b) { uint64_t x = (*(pw_t *const *)a)->K, y = (*(pw_t *const *)b)->K; return x < y ? -1 : x > y; }
static void *pow_main(void *arg) {         // builds every slot's power (and transform) in increasing K
  (void)arg;
  pthread_setname_np(pthread_self(), "power");
  _flint_set_num_workers(TH > 1 ? TH - 1 : 0);
  static pw_t *order[MAXD * 256]; int no = 0;
  for (int d = 0; d <= DEPTH; d++) for (int i = 0; i < NPW[d]; i++) order[no++] = &PW[d][i];
  qsort(order, no, sizeof(order[0]), cmpK);
  for (int i = 0; i < no; i++) {
    pw_t *s = order[i];
    if (!s->needed && !ALLPOW) { atomic_store_explicit(&s->ready, 1, memory_order_release); continue; }
    if (s->d < DD_) { s->dp = dpow3(s->K); atomic_store_explicit(&s->ready, 1, memory_order_release); continue; }   // disk power
    pc_t *e = pow3(s->K);
#ifdef USE_CUDA
    if (GPU_ON && !e->gpre && s->K >= GPU_KMIN && !is_leaf(s->K)) {   // the GPU's transform first; FLINT's if it declines
      size_t amax = (size_t)(s->K * LOG2_3) + 8, len = 1; while (len < amax + e->n) len <<= 1;
      int keep = GPU_VRAM_USED + 24.0 * (double)len <= GPU_VRAM_CAP;   // 3 primes x 8 bytes per point (an estimate)
      e->gpre = gpu_precomp_init(e->p, e->n, amax, keep);
      if (e->gpre) {
        double b = (double)gpu_precomp_bytes(e->gpre);
        e->gamax = amax; GPU_NPRE++; GPU_PRE_BYTES += b;
        if (gpu_precomp_in_vram(e->gpre)) { GPU_VRAM_USED += b; GPU_NPRE_VRAM++; }
      }
    }
    if (!e->gpre)
#endif
    if (!e->rfft && RFFTK && s->K <= RFFTK && s->K >= RFFTK_LO && !is_leaf(s->K)) {
      size_t amax = (size_t)(s->K * LOG2_3) + 8;
      e->rfft = hp_rfft_init(e->p, e->n, amax);
    }
#ifdef USE_CUDA
    if (!e->gpre)
#endif
    if (!e->pre && !e->rfft && s->K >= PREK && !is_leaf(s->K)) {
      size_t amax = (size_t)(s->K * LOG2_3) + 8;
      double est = 8.0 * 8 * 2.0 * (double)(amax + e->n) * 64 / 112;   // np*2^depth doubles, upper estimate
      if (PRE_BYTES + est <= PREMB * 1048576.0) {
        hp_precomp_t *M = malloc(sizeof *M);
        int ok = PNP && s->K <= PNK && s->K >= PNK_LO ? hp_precomp_init_np(M, e->p, e->n, amax, PNP) : hp_precomp_init(M, e->p, e->n, amax);
        if (ok) { e->pre = M; PRE_BYTES += (double)M->np * M->stride * 8; } else free(M);
      }
    }
    s->p = e->p; s->n = e->n; s->pre = e->pre; s->rfft = e->rfft;
#ifdef USE_CUDA
    s->gpre = e->gpre; s->gamax = e->gamax;
#endif
    if (PRIME) s->pres = resid(&RC, e->p, e->n);
    atomic_store_explicit(&s->ready, 1, memory_order_release);
  }
  flint_cleanup(); hp_release_buffer();
  return 0;
}
static inline pw_t *getpow(int d, uint64_t K) {
  for (int i = 0; i < NPW[d]; i++) if (PW[d][i].K == K) {
    pw_t *s = &PW[d][i];
    if (!atomic_load_explicit(&s->ready, memory_order_acquire)) {      // the power thread is behind: timed (-v)
      double t0 = now();
      while (!atomic_load_explicit(&s->ready, memory_order_acquire)) sched_yield();
      POWWAIT += now() - t0; NPOWWAIT++;
    }
    return s;
  }
  fprintf(stderr, "missing pow d=%d K=%lu\n", d, (unsigned long)K); exit(1);
}
// z = q * P (P = 3^(64K) or its low bl limbs)
// [DISK] test hook, env HYDRA_MULSER=LIMBS: RAM products of at least LIMBS limbs (without a cached transform) run one
// at a time, their FFT scratch freed before the next starts, to measure how much of the in-RAM peak comes from
// products of different depths computing at the same moment (they start together on the left spine)
static size_t MULSER = SIZE_MAX; static pthread_mutex_t MULSER_M = PTHREAD_MUTEX_INITIALIZER;
__attribute__((constructor)) static void mulser_init(void) { const char *e = getenv("HYDRA_MULSER"); if (e) MULSER = strtoull(e, 0, 10); }
#ifdef USE_CUDA
#define PWGPU(d) (PW[d][0].gpre != 0)
#else
#define PWGPU(d) 0
#endif
static int WTD[MAXD];     // lane PIPE (cores) -WD / -WA: threads per cached-transform product at depth d (0: WTH)
static void mulP(limb *z, const limb *q, size_t qn, const pw_t *s, size_t pn) {
#ifdef USE_CUDA
  if (s->gpre && pn == s->n && qn <= s->gamax) {        // -GPU: the cached GPU transform (thread-safe; CPU below if declined)
    if (qn && gpu_mul_precomp(z, q, qn, s->gpre)) return;
    if (qn) atomic_fetch_add_explicit(&GPU_NDECL, 1, memory_order_relaxed);
  }
#endif
  if (s->rfft && pn == s->n && qn <= hp_rfft_anmax(s->rfft)) {
    hp_rfft_mul(z, q, qn, s->rfft);
    return;
  }
  if (s->pre && pn == s->n && qn <= s->pre->an_max) {
    int t = s->d >= 0 && s->d < MAXD ? WTD[s->d] : 0;     // the depth's count; uncached products (below) keep WTH
    if (t > 0) { int old = flint_set_num_workers(t - 1); hp_mul_precomp(z, q, qn, s->pre); flint_reset_num_workers(old); }
    else hp_mul_precomp(z, q, qn, s->pre);
  }
  else if (qn + pn >= MULSER) { pthread_mutex_lock(&MULSER_M); mul(z, q, qn, s->p, pn); flint_cleanup(); pthread_mutex_unlock(&MULSER_M); }
  else mul(z, q, qn, s->p, pn);
}

// ---- per-depth workers -------------------------------------------------------------------------
struct helper_s;
typedef struct {
  _Atomic int st;                     // 0 idle, 1 job, 2 done
  char pad0[60];
  const limb *a; size_t an; const pw_t *s; size_t pn; limb *z;
  pthread_t th; int d; int spin; int cpu; struct helper_s *h; limb *zb[2];
  uint64_t cyc_mul, cyc_wait, nmul;
  char pad[64];
  // M3 (-M3): a two-slot job queue; every job is a product followed by its add into the node's output (low limbs
  // first, progress published), handed over by main when the node's B part is done
  _Atomic uint64_t mposted, aposted; char pad1[48];   // main: jobs posted, add hand-overs posted
  _Atomic uint64_t pdone, mdone; char pad2[48];       // worker: products done (input read), jobs done (add included)
  _Atomic int mbell, msleep;                            // futex word (bumped on every post); the worker is napping
  struct { const limb *a; size_t an; const pw_t *s; size_t pn; struct pend_s *ip; uint64_t ipseq; size_t ineed;
           limb *ao; size_t aon; struct pend_s *ap; uint64_t apseq; int noadd; size_t lo0; limb cy0; } mj[2];   // noadd: product only; lo0, cy0: main did the add below lo0 (-M3 4)
  uint64_t cyc_add;
  uint64_t tpost, tfin, cyc_hand, cyc_back, nback;   // -TP: main's post, the product's end; hand-over (post -> worker start), hand-back (end -> main sees it while waiting)
} worker_t;
#include "m3add.h"     // PIPE lane, M3: progress records and the low-first trailing add (fftp/m3add.h)
static pend_t MPEND[64][2] __attribute__((aligned(64)));
static worker_t W[MAXD];
static limb *TBUF[MAXD], *TMP[MAXD];
static uint64_t CYC_ADD[MAXD], CYC_MULI[MAXD], NNODE[MAXD];
static int M3;                                  // -M3: 1 workers add their products, main waits for each add;
                                                // 2 main waits only for the limbs it reads; 3 workers also wait for their inputs;
                                                // 4 as 3, and main adds the low block of each product itself at the hand-over;
                                                // 5 as 4, but main waits for q (as 2) instead of the workers
#define M3_MAINQ (M3 < 3 || M3 == 5)            // main waits until a product's q is final before posting it
static int M3S;                                 // -M3S 1: M3 workers wait for the hand-over spinning (no nap, no yields)
static uint64_t M3K;                            // -M3K: only depths with K >= M3K add on the worker (smaller adds cost
                                                // less on main than the hand-over's cross-core round trip)
static uint64_t CYC_M3W[MAXD];                  // main's waits on M3 progress (per depth of the waiting node)
static const char *volatile M3SITE; static volatile int M3SITED;   // debugging (env M3DEBUG): where main waits
static void *m3_watchdog(void *arg) {
  (void)arg;
  for (;;) { sleep(2); fprintf(stderr, "M3DEBUG main at %s (depth %d);", M3SITE ? M3SITE : "-", M3SITED);
    for (int d = 0; d < MAXD; d++) if (atomic_load(&W[d].mposted)) fprintf(stderr, " W%d p%lu a%lu pd%lu md%lu", d, (unsigned long)W[d].mposted, (unsigned long)W[d].aposted, (unsigned long)W[d].pdone, (unsigned long)W[d].mdone);
    fprintf(stderr, "\n"); }
  return 0;
}
#define M3AT(site, d) (M3SITE = (site), M3SITED = (d))
// per buffer: the last add into it (its record and seq) and the last worker reading an input from it
typedef struct { limb *buf; pend_t *p; uint64_t pseq; size_t ub; uint64_t rmask; uint64_t rseq[MAXD]; } pbuf_t;   // readers: depths in rmask, job seq per depth
static pbuf_t PB[256]; static const limb *PBK[256]; static int NPB;   // PBK: the keys, contiguous (looked up at every leaf)
static pbuf_t *pb_find(const limb *buf, int create) {
  for (int i = 0; i < NPB; i++) if (PBK[i] == buf) return &PB[i];
  if (!create) return 0;
  for (int i = 0; i < NPB; i++) if (!PB[i].p && !PB[i].rmask) { memset(&PB[i], 0, sizeof PB[i]); PB[i].buf = (limb *)buf; PBK[i] = buf; return &PB[i]; }
  if (NPB == 256) { fprintf(stderr, "M3: too many live buffers\n"); exit(1); }
  memset(&PB[NPB], 0, sizeof PB[NPB]); PB[NPB].buf = (limb *)buf; PBK[NPB] = buf; return &PB[NPB++];
}
static inline void m3_wait_read(int d, const limb *buf, size_t need) {    // main is about to read buf[0..need)
  pbuf_t *b = M3 ? pb_find(buf, 0) : 0;
  if (!b || !b->p) return;
  M3AT("wait_read", d); uint64_t t0 = ticks(); pend_spin(b->p, b->pseq, need); CYC_M3W[d] += ticks() - t0; M3AT(0, d);
}
// before buf is rewritten from scratch: its adds and its last input reader must be finished
static void m3_quiesce(int d, const limb *buf) {
  pbuf_t *b = M3 ? pb_find(buf, 0) : 0;
  if (!b) return;
  uint64_t t0 = ticks(); M3AT("quiesce", d);
  if (b->p) pend_spin(b->p, b->pseq, SIZE_MAX);
  for (int e = 0; e < MAXD; e++) if (b->rmask >> e & 1)
    for (long i = 0; atomic_load_explicit(&W[e].pdone, memory_order_acquire) < b->rseq[e]; i++) { (void)i; cpu_relax(); }
  CYC_M3W[d] += ticks() - t0;
  b->p = 0; b->rmask = 0;
}
// the whole number in buf, final: returns its normalized length (ub: an upper bound)
static size_t m3_drain(const limb *buf, size_t ub) {
  pbuf_t *b = M3 ? pb_find(buf, 0) : 0;
  if (b && b->p) { M3AT("drain", -1); pend_spin(b->p, b->pseq, SIZE_MAX); if (atomic_load_explicit(&b->p->seq, memory_order_acquire) == b->pseq) ub = b->p->len < ub ? b->p->len : ub; b->p = 0; }
  return norm(buf, ub);
}
static inline int m3_pending(const limb *buf) { pbuf_t *b = M3 ? pb_find(buf, 0) : 0; return b && b->p; }
// a length bound for buf, exact if its last add has finished (bounds must not compound from node to node)
static size_t m3_len(const limb *buf, size_t ub) {
  pbuf_t *b = M3 ? pb_find(buf, 0) : 0;
  if (!b || !b->p) return ub;
  const pend_t *p = b->p;
  if (atomic_load_explicit(&p->seq, memory_order_acquire) == b->pseq && atomic_load_explicit(&p->done, memory_order_acquire)) return p->len < ub ? p->len : ub;
  return ub;
}
static void fwait(_Atomic int *a, int v) { syscall(SYS_futex, a, FUTEX_WAIT_PRIVATE, v, NULL, NULL, 0); }
static void fwake(_Atomic int *a) { syscall(SYS_futex, a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }
// spin (pause), then yield, then nap on the futex with a 100 us timeout: a poster that skips the wake (spinning
// depths) costs a sleeper at most one nap, and idle threads stop burning cores.
static void fnap(_Atomic int *a, int v) { struct timespec ts = {0, BLOCK ? 10000000 : 100000}; syscall(SYS_futex, a, FUTEX_WAIT_PRIVATE, v, &ts, NULL, 0); }   // -BL: posters always wake; 10 ms backstop
static int SPINONLY;    // -WS 1: waits between main and its spinning workers spin only (no sched_yield, no naps)
static __thread int MYSPIN;   // -WS 1 applies to this thread: main, or a spinning worker, pinned to its own cpu (never
                              // on shared cpus: with -P or a worker left without a core, spin-only waits starve the
                              // threads they wait for; whale, 4 cpus, -P: 4.4 -> 67 s at 3,333,333 steps)
static void wait_for(_Atomic int *a, int want, long spins) {
  if (BLOCK) spins = 0;
  if (SPINONLY && MYSPIN && spins == 1L << 30) { while (atomic_load_explicit(a, memory_order_acquire) != want) cpu_relax(); return; }
  for (long i = 0; i < spins; i++) {
    if (atomic_load_explicit(a, memory_order_acquire) == want) return;
    if (i < 4096) cpu_relax(); else if (i < 4096 + 2000) sched_yield(); else break;
  }
  int v;
  while ((v = atomic_load_explicit(a, memory_order_acquire)) != want) fnap(a, v);
}
static void pin_to(int cpu) {
  if (!PIN || cpu < 0) return;
  cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(cpu % CPU_SETSIZE, &cs);
  pthread_setaffinity_np(pthread_self(), sizeof cs, &cs);
}
// Split products for mid depths: T = (q1 X + q0)(P1 Y + P0); the worker does q0 P0 (straight into T), three
// helpers do q1 P1 (straight into T), q0 P1 and q1 P0 (own buffers, added in by the worker).
typedef struct helper_s { _Atomic int st; char pad0[60]; const limb *a, *b; size_t an, bn; limb *z; int cpu; char pad[64]; } helper_t;
static void *helper_main(void *arg) {
  helper_t *h = arg;
  pin_to(h->cpu);
  for (;;) {
    wait_for(&h->st, 1, 1L << 30);
    mul(h->z, h->a, h->an, h->b, h->bn);
    atomic_store_explicit(&h->st, 2, memory_order_release);
  }
  return 0;
}
static uint64_t SPLO = 1, SPHI = 0;          // split products off by default until measured (-S lo hi)
static void split_mul(worker_t *w) {
  const limb *q = w->a, *P = w->s->p; size_t qn = w->an, pn = w->pn, hq = qn / 2, hp = pn / 2;
  helper_t *H = w->h; limb *T = w->z;
  H[0].a = q + hq; H[0].an = qn - hq; H[0].b = P + hp; H[0].bn = pn - hp; H[0].z = T + hq + hp;    // q1 P1
  H[1].a = q;      H[1].an = hq;      H[1].b = P + hp; H[1].bn = pn - hp; H[1].z = w->zb[0];       // q0 P1
  H[2].a = q + hq; H[2].an = qn - hq; H[2].b = P;      H[2].bn = hp;      H[2].z = w->zb[1];       // q1 P0
  for (int i = 0; i < 3; i++) atomic_store_explicit(&H[i].st, 1, memory_order_release);
  mul(T, q, hq, P, hp);                                                                          // q0 P0
  for (int i = 0; i < 3; i++) { wait_for(&H[i].st, 2, 1L << 30); atomic_store_explicit(&H[i].st, 0, memory_order_relaxed); }
  // T[hp ..] += q0 P1 ; T[hq ..] += q1 P0   (both fit: the full product has qn + pn limbs)
  size_t n1 = hq + pn - hp, n2 = qn - hq + hp;
  mpn_add(T + hp, T + hp, qn + pn - hp, w->zb[0], n1);
  mpn_add(T + hq, T + hq, qn + pn - hq, w->zb[1], n2);
}
// M3 worker: jobs in order; each = [wait for the input's progress (-M3 3)], product, [hand-over], add into the output
static void m3_bell_wait(worker_t *w, _Atomic uint64_t *ctr, uint64_t want, int how) {   // how: 0 as wait_for (spin,
  for (long i = 0; atomic_load_explicit(ctr, memory_order_acquire) < want; i++) {           // 2000 yields, naps); 1 spin
    if (i < 4096 || how == 2) cpu_relax();     // then nap (no yields); 2 spin only. Naps: 100 us futex, woken by posts
    else if (how == 0 && i < 4096 + 2000) sched_yield();
    else {                                      // nap; main wakes us only if it sees msleep (seq_cst both sides; the
      int v = atomic_load(&w->mbell);           // 100 us timeout is the backstop against a lost wake-up)
      atomic_store(&w->msleep, 1);
      if (atomic_load(ctr) < want) fnap(&w->mbell, v);
      atomic_store(&w->msleep, 0);
    }
  }
}
static void worker_m3(worker_t *w) {
  for (uint64_t seq = 1;; seq++) {
    m3_bell_wait(w, &w->mposted, seq, 0);
    __typeof__(&w->mj[0]) j = &w->mj[seq & 1];
    if (j->ip) pend_wait(j->ip, j->ipseq, j->ineed);
    uint64_t t0 = ticks();
    limb *z = TBUF[w->d];
    if (TEAMS[w->d] && j->s->pre && j->pn == j->s->n && j->an <= j->s->pre->an_max) hp_mul_precomp_team(z, j->a, j->an, j->s->pre, TEAMS[w->d], 0);
    else mulP(z, j->a, j->an, j->s, j->pn);
    if (FAULT_D == w->d && w->nmul == 3) z[j->an / 2] ^= 1ull << 33;     // test hook (env HYDRA_FAULT=depth)
    int chk = PRIME && j->an + j->pn >= CHKMIN;
    uint64_t ra = 0, rp = 0; size_t zn = j->an + j->pn;
    if (chk) { ra = resid(&RC, j->a, j->an); rp = j->pn == j->s->n ? j->s->pres : resid(&RC, j->s->p, j->pn); }
    atomic_store_explicit(&w->pdone, seq, memory_order_release);        // the input has been read
    if (zn >= RELEASE) { flint_cleanup(); hp_release_buffer(); }
    w->cyc_mul += ticks() - t0; w->nmul++;
    if (chk) {
      if (r_mulmod(ra, rp, PRIME) != resid(&RC, z, zn)) { fprintf(stderr, "INTEGRITY FAILURE: RAM product residue (depth %d, %zu limbs)\n", w->d, zn); exit(3); }
      NCHK++;
    }
    if (j->noadd) { atomic_store_explicit(&w->mdone, seq, memory_order_release); continue; }   // main adds it (old path)
    m3_bell_wait(w, &w->aposted, seq, M3S ? 2 : 1);
    uint64_t t1 = ticks();
    limb cy = j->cy0;
    m3_add_part(j->ao, j->aon, z, norm(z, zn), MPEND[w->d][seq & 1].ub, j->ap, j->apseq, &MPEND[w->d][seq & 1], j->lo0, SIZE_MAX, &cy, 1);
    w->cyc_add += ticks() - t1;
    atomic_store_explicit(&w->mdone, seq, memory_order_release);
  }
}
// z = a * P on this worker: its team, else one thread (the -SM path never uses the split helpers)
static void wmul(worker_t *w, limb *z, const limb *a, size_t an, const pw_t *s, size_t pn) {
  if (TEAMS[w->d] && s->pre && pn == s->n && an <= s->pre->an_max) hp_mul_precomp_team(z, a, an, s->pre, TEAMS[w->d], 0);
  else mulP(z, a, an, s, pn);
}
static void old_job(worker_t *w) {     // the product posted through w->st (old path)
    uint64_t t0 = ticks();
    if (ll_team_prof) w->cyc_hand += t0 - w->tpost;
    if (TEAMS[w->d] && w->s->pre && w->pn == w->s->n && w->an <= w->s->pre->an_max) hp_mul_precomp_team(w->z, w->a, w->an, w->s->pre, TEAMS[w->d], 0);
    else if (w->h && w->an >= 8 && w->pn >= 8 && w->pn == w->s->n) split_mul(w);
    else mulP(w->z, w->a, w->an, w->s, w->pn);
    if (FAULT_D == w->d && w->nmul == 3) w->z[w->an / 2] ^= 1ull << 33;     // test hook (env HYDRA_FAULT=depth)
    // residue check mod PRIME: the input's residue now (the main thread may reuse that buffer soon), the output's
    // after the hand-off (only this worker's next product overwrites it), so the check stays off the chain
    int chk = PRIME && w->an + w->pn >= CHKMIN;
    uint64_t ra = 0, rp = 0; size_t zn = w->an + w->pn;
    if (chk) { ra = resid(&RC, w->a, w->an); rp = w->pn == w->s->n ? w->s->pres : resid(&RC, w->s->p, w->pn); }
    if (w->an + w->pn >= RELEASE) { flint_cleanup(); hp_release_buffer(); }
    { uint64_t te = ticks(); w->cyc_mul += te - t0; w->nmul++; w->tfin = te; }
    atomic_store_explicit(&w->st, 2, memory_order_release);
    if (!w->spin) fwake(&w->st);
    if (chk) {
      if (r_mulmod(ra, rp, PRIME) != resid(&RC, w->z, zn)) {
        fprintf(stderr, "INTEGRITY FAILURE: RAM product residue (depth %d, %zu limbs)\n", w->d, zn); exit(3); }
      NCHK++;
    }
}
static void worker_sm(worker_t *w);    // sums.c: the -SM job queue (and old jobs)
// lane PIPE (cores): threads per big product by depth (K >= WTHK). -WD K:t[,K:t...]: a depth gets the t of the largest
// listed K at or below its KMAX (FLINT's pool: t - 1 helpers for the products that use the depth's cached transform;
// uncached products, e.g. the top depths beyond the transform budget, keep WTH; a napping team: size t). -WA ns file [frac]: from a table
// of measured product times (lines "pool|team K t ms", box/tabcores.py from bigbench), each depth gets the fewest
// threads whose time is at most frac (-WAF, default 0.75) of its window, 64 KMAX steps x ns. Pool counts are capped
// at WTH (and 8, hp_mul_precomp's most); -v prints the counts used. -TB K1 K2: napping teams (helpers nap
// between products and float on the chain side's free cpus) at K1 <= KMAX <= K2 instead of the pool (size: the
// depth's count, else -TBS s, default 6; -TBQ 0|1: their phases hub / flat, default as -TQ). Without these options
// nothing changes (WTH threads from the pool).
static int WDN; static uint64_t WDK[32]; static int WDT[32];
static double WARATE, WAFRAC = 0.75; static const char *WAFILE;
static uint64_t TBLO, TBHI; static int TBS = 6, TBQ = -1;   // -TBQ 0|1: the -TB teams' phases hub / flat (default: as -TQ)
static int BIGT[MAXD];     // depth has a napping big team (-TB); WTD (per-depth threads) is with mulP
typedef struct { int team; uint64_t K; int t; double ms; } wa_row_t;
static wa_row_t WAR[1024]; static int WARN;
static void wa_load(const char *f) {
  FILE *fp = fopen(f, "r"); if (!fp) { fprintf(stderr, "-WA: cannot read %s\n", f); exit(2); }
  char kind[16]; unsigned long long K; int t; double ms;
  while (WARN < 1024 && fscanf(fp, "%15s %llu %d %lf", kind, &K, &t, &ms) == 4) WAR[WARN++] = (wa_row_t){!strcmp(kind, "team"), K, t, ms};
  fclose(fp);
  if (!WARN) { fprintf(stderr, "-WA: no rows in %s\n", f); exit(2); }
}
// the table's time (ms) for t threads at K: log-log between the nearest table Ks; beyond them, scaled by K log K
static double wa_time(int team, uint64_t K, int t) {
  double lo = 0, hi = 0; uint64_t klo = 0, khi = 0;
  for (int i = 0; i < WARN; i++) { const wa_row_t *r = &WAR[i]; if (r->team != team || r->t != t) continue;
    if (r->K <= K && r->K > klo) klo = r->K, lo = r->ms;
    if (r->K >= K && (!khi || r->K < khi)) khi = r->K, hi = r->ms; }
  if (!klo && !khi) return -1;
  if (klo == K) return lo;
  if (klo && khi) return exp(log(lo) + log((double)K / klo) / log((double)khi / klo) * (log(hi) - log(lo)));
  uint64_t k0 = klo ? klo : khi; double m0 = klo ? lo : hi;
  return m0 * ((double)K * log2((double)K)) / ((double)k0 * log2((double)k0));
}
static int wa_pick(int team, uint64_t K) {
  double win = 64.0 * (double)K * WARATE * 1e-6; int tmax = 0;
  for (int t = 1; t <= 64; t++) {
    double T = wa_time(team, K, t); if (T < 0) continue;
    tmax = t; if (T <= WAFRAC * win) return t;
  }
  return tmax;                                  // none fits: the most threads the table has
}
static void *worker_main(void *arg) {
  worker_t *w = arg;
  pthread_setname_np(pthread_self(), TEAMS[w->d] ? "wteam" : KMAX[w->d] >= 16384 ? "wbig" : "wsmall");
  pin_to(w->cpu);
  MYSPIN = PIN && w->cpu >= 0 && w->spin;
  _flint_set_num_workers(KMAX[w->d] >= WTHK ? (int)WTH - 1 : 0);     // -WD / -WA lower it per cached product (mulP)
  if (M3) { worker_m3(w); return 0; }
  if (SM) { worker_sm(w); return 0; }
  for (;;) {
    wait_for(&w->st, 1, w->spin ? 1L << 30 : 20000);
    old_job(w);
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
static size_t sm_root(int d, const limb *in, size_t n, uint64_t K, limb *out);   // sums.c
static void sm_bell(int d);
static void pipe_cert_hook(void *ctx, const limb *x, size_t n, unsigned c) { cert_leaf((cert_t *)ctx, x, n, (uint32_t)c); }
// B(r, K) = H^(64K)(r) for r < 2^(64K): on the pipeline when it can take the node, else the recursion
static size_t Bp(int d, const limb *r, size_t rn, uint64_t K, limb *out, size_t bl) {
  if (!bl && PIPE && K <= PIPEK && K % PIPEC == 0) {
    m3_wait_read(d, r, rn);                                           // M3: the input's low limbs must be final
    uint64_t t0 = ticks();
    size_t on = pipe_A(PIPE, out, r, rn, K);
    if (on != PIPE_NOFIT) { CYC_PIPE[d] += ticks() - t0; NPIPE[d]++; return on; }
  }
  if (PIPEPROF && !PIN_B && !bl && K <= PIPEPROF) {     // profile only: the recursion's cost for this node
    PIN_B = 1; uint64_t t0 = ticks();
    size_t on = B(d, r, rn, K, out, bl);
    CYC_PIPE[d] += ticks() - t0; NPIPE[d]++; PIN_B = 0;
    return on;
  }
  return B(d, r, rn, K, out, bl);
}
// out = H^(64K)(in) [mod 2^(64 bl) if bl]; out must not alias in. Returns normalized length.
static size_t A(int d, const limb *in, size_t n, uint64_t K, limb *out, size_t bl) {
  if (M3 && bl) n = m3_drain(in, n);                                  // truncated nodes keep the old path on whole numbers
  if (bl) { if (n > K + bl) n = norm(in, K + bl); if (bl >= n + (size_t)(K * LOG2_15) + 2) bl = 0; }
  if (SM && !bl && K > PIPEK && d >= DD) return sm_root(d, in, n, K, out);   // -SM: sums instead of adds below here
  if (!bl && K <= LLK) { m3_wait_read(d, in, n); NNODE[d]++; if (CERT) cert_leaf(CERT, in, n < K ? n : K, (uint32_t)K); return ll2_A(out, in, n, K); }
  if (!bl && PIPEA && PIPE && K <= PIPEK && K % PIPEC == 0 && pipe_outcap(PIPE, n, K)) {   // -PA: q in the pipeline too
    m3_wait_read(d, in, n);
    uint64_t t0 = ticks();
    size_t on = pipe_A(PIPE, out, in, n, K);
    CYC_PIPE[d] += ticks() - t0; NPIPE[d]++; NNODE[d]++;
    return on;
  }
  int pend_in = m3_pending(in);                                       // M3: in may still be receiving adds (n is a bound)
  const pw_t *s = 0; size_t pn = 0, qn = n > K ? n - K : 0, rn = n > K ? (pend_in ? K : norm(in, K)) : n;
  const limb *q = in + K;
  if (qn && pend_in && !slot(d, K)->needed) qn = 0;                   // the size walk proves this q is zero
  if (qn) { s = getpow(d, K); pn = s->n; if (bl && pn > bl) pn = norm(s->p, bl); if (bl && qn > bl) qn = norm(q, bl); }
  size_t on;
  if (is_leaf(K)) {
    m3_wait_read(d, in, n);
    if (CERT) cert_leaf(CERT, in, rn, (uint32_t)K);
    memcpy(out, in, rn * sizeof(limb));
    on = rounds(out, rn, K * (64 / TB));
    if (bl && on > bl) on = norm(out, bl);
    if (qn && pn) {
      limb *t = TBUF[d]; mul(t, q, qn, s->p, pn); size_t tn = norm(t, qn + pn);
      if (bl && tn > bl) tn = norm(t, bl);
      add_into(out, &on, t, tn);
    }
  } else if (qn && pn && K >= PARK && HASW[d] && M3 && !bl && K >= M3K) {
    // M3: the worker multiplies, then adds its product into out itself once the B part is there; main goes on
    worker_t *w = &W[d];
    uint64_t seq = atomic_load_explicit(&w->mposted, memory_order_relaxed) + 1, t0 = ticks(); M3AT("slot", d);
    for (long i = 0; seq > 2 && atomic_load_explicit(&w->mdone, memory_order_acquire) < seq - 2; i++) { (void)i; cpu_relax(); }
    pbuf_t *ib = pb_find(in, 0);
    pend_t *ip = ib ? ib->p : 0; uint64_t ipseq = ib ? ib->pseq : 0;
    if (ip && M3_MAINQ) { pend_spin(ip, ipseq, n); ip = 0; }        // -M3 1/2/5: main waits until q is final
    CYC_M3W[d] += ticks() - t0;
    __typeof__(&w->mj[0]) j = &w->mj[seq & 1];
    j->a = q; j->an = qn; j->s = s; j->pn = pn; j->ip = ip; j->ipseq = ipseq; j->ineed = n; j->noadd = 0;
    { pbuf_t *rb = pb_find(in, 1); rb->rmask |= 1ull << d; rb->rseq[d] = seq; }
    atomic_store_explicit(&w->mposted, seq, memory_order_release);
    atomic_fetch_add(&w->mbell, 1); if (atomic_load(&w->msleep)) fwake(&w->mbell);
    on = Bp(d, in, rn, K, out, bl);
    pbuf_t *ob = pb_find(out, 1);
    pend_t *me = &MPEND[d][seq & 1];
    size_t pub = ob->p ? m3_len(out, ob->ub) : 0, aon = pub > on ? pub : on;
    { size_t nt = m3_len(in, n); if (nt < n && qn) { qn = nt > K ? nt - K : 0; } }   // tighter q bound for ub only
    atomic_store_explicit(&me->seq, seq, memory_order_release);      // waiters on the record's previous job see it over
    atomic_store_explicit(&me->prog, 0, memory_order_relaxed); atomic_store_explicit(&me->done, 0, memory_order_relaxed);
    me->ub = (aon > qn + pn ? aon : qn + pn) + 1;
    j->ao = out; j->aon = aon; j->ap = ob->p; j->apseq = ob->pseq; j->lo0 = 0; j->cy0 = 0;
    if (M3 >= 4) {                  // main adds the low block itself (all the next leaf reads), the worker the rest
      uint64_t t0 = ticks(); M3AT("own block", d);
      for (long i = 0; atomic_load_explicit(&w->pdone, memory_order_acquire) < seq; i++) { (void)i; cpu_relax(); }
      w->cyc_wait += ticks() - t0;
      limb cy = 0;
      m3_add_part(out, aon, TBUF[d], norm(TBUF[d], j->an + j->pn), me->ub, j->ap, j->apseq, me, 0, M3BLK, &cy, 0);
      j->lo0 = M3BLK; j->cy0 = cy;
    }
    ob->p = me; ob->pseq = seq; ob->ub = me->ub;
    atomic_store_explicit(&w->aposted, seq, memory_order_release);
    atomic_fetch_add(&w->mbell, 1); if (atomic_load(&w->msleep)) fwake(&w->mbell);
    on = M3 == 1 ? m3_drain(out, me->ub) : me->ub;
  } else if (qn && pn && K >= PARK && HASW[d]) {
    worker_t *w = &W[d];
    uint64_t mseq = 0;
    if (M3) {                       // the worker runs the M3 queue: a product-only job (truncated: in was drained at
      mseq = atomic_load_explicit(&w->mposted, memory_order_relaxed) + 1; M3AT("old slot", d);   // entry; K < M3K: in may
      for (long i = 0; mseq > 2 && atomic_load_explicit(&w->mdone, memory_order_acquire) < mseq - 2; i++) { (void)i; cpu_relax(); }
      pbuf_t *ib = pend_in ? pb_find(in, 0) : 0;                       // still receive a larger depth's add)
      pend_t *ip = ib ? ib->p : 0; uint64_t ipseq = ib ? ib->pseq : 0;
      if (ip && M3_MAINQ) { uint64_t t0 = ticks(); pend_spin(ip, ipseq, n); CYC_M3W[d] += ticks() - t0; ip = 0; }
      __typeof__(&w->mj[0]) j = &w->mj[mseq & 1];
      j->a = q; j->an = qn; j->s = s; j->pn = pn; j->ip = ip; j->ipseq = ipseq; j->ineed = n; j->noadd = 1;
      atomic_store_explicit(&w->mposted, mseq, memory_order_release);
      atomic_fetch_add(&w->mbell, 1); if (atomic_load(&w->msleep)) fwake(&w->mbell);
    } else {
      w->a = q; w->an = qn; w->s = s; w->pn = pn; w->z = TBUF[d];
      if (ll_team_prof) w->tpost = ticks();
      atomic_store_explicit(&w->st, 1, memory_order_release);
      if (!w->spin) fwake(&w->st);
      if (SM) sm_bell(d);                     // an -SM worker naps on its queue's bell
    }
    on = Bp(d, in, rn, K, out, bl);
    int prof = K >= PROFK;
    uint64_t t0 = prof ? ticks() : 0;
    if (M3) { M3AT("old wait", d); for (long i = 0; atomic_load_explicit(&w->mdone, memory_order_acquire) < mseq; i++) { (void)i; cpu_relax(); } }
    else { wait_for(&w->st, 2, w->spin ? 1L << 30 : 20000); atomic_store_explicit(&w->st, 0, memory_order_relaxed); }
    uint64_t t1 = prof ? ticks() : 0; if (prof) w->cyc_wait += t1 - t0;
    if (prof && ll_team_prof && w->tfin > t0) { w->cyc_back += t1 - w->tfin; w->nback++; }
    if (M3) on = m3_drain(out, on);
    size_t tn = norm(TBUF[d], qn + pn); if (bl && tn > bl) tn = norm(TBUF[d], bl);
    add_into(out, &on, TBUF[d], tn);
    if (prof) CYC_ADD[d] += ticks() - t1;
  } else {
    int prof = K >= PROFK;
    if (qn && pn) {
      m3_wait_read(d, in, n);
      uint64_t t0 = prof ? ticks() : 0;
      mulP(TBUF[d], q, qn, s, pn);
      if (prof) CYC_MULI[d] += ticks() - t0;
    }
    on = Bp(d, in, rn, K, out, bl);
    if (qn && pn) {
      if (M3) on = m3_drain(out, on);
      uint64_t t1 = prof ? ticks() : 0;
      size_t tn = norm(TBUF[d], qn + pn); if (bl && tn > bl) tn = norm(TBUF[d], bl);
      add_into(out, &on, TBUF[d], tn);
      if (prof) CYC_ADD[d] += ticks() - t1;
    }
  }
  if (bl && on > bl) on = norm(out, bl);
  NNODE[d]++;
  return on;
}
static size_t B(int d, const limb *r, size_t rn, uint64_t K, limb *out, size_t bl) {
  if (!rn) return 0;
  uint64_t k1 = split(K);
  m3_quiesce(d, TMP[d]);                                              // M3: TMP[d] is rewritten from scratch
  size_t m = A(d + 1, r, rn, k1, TMP[d], bl ? bl + (K - k1) : 0);
  return A(d + 1, TMP[d], m, K - k1, out, bl);
}

#include "sums.c"
#include <omp.h>
#include "dlevel.c"

int main(int argc, char **argv) {
  uint64_t N = 0, X = 10; const char *outf = 0; size_t BL = 0, BLOUT = 0;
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
    else if (!strcmp(argv[i], "-k")) PREK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-m")) PREMB = atof(argv[++i]);
    else if (!strcmp(argv[i], "-s")) SPINK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-v")) VERB = 1;
    else if (!strcmp(argv[i], "-L")) LLK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-Z")) CERTTH = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-PK")) PIPEK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PC")) PIPEC = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-PM")) PIPEM = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-PE")) PIPEEARLY = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-UW")) UNPINW = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-DC")) DCPUS = atoi(argv[++i]);   // [DISK] the disk products, their OpenMP teams and the I/O pool on the highest n free cpus, the chain side on the rest
    else if (!strcmp(argv[i], "-TP")) ll_team_prof = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-TQ")) ll_team_flat = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-TC")) ll_team_crt = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-WS")) SPINONLY = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-PG")) { PGF = atoi(argv[++i]); PGG = atoi(argv[++i]);
      if (i + 2 < argc && argv[i + 1][0] != '-') { PGF2 = atoi(argv[++i]); PGG2 = atoi(argv[++i]); } }
    else if (!strcmp(argv[i], "-TK")) { TKK = strtoull(argv[++i], 0, 10); TKS = atoi(argv[++i]); }
    else if (!strcmp(argv[i], "-PS")) PIPES = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-PU")) PIPEU = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PA")) PIPEA = 1;
    else if (!strcmp(argv[i], "-M3")) M3 = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-M3K")) M3K = strtoull(argv[++i], 0, 0);
    else if (!strcmp(argv[i], "-M3S")) M3S = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-BL")) BLOCK = 1;      // was -B, which shadowed the older -B (synchronous powers)
    else if (!strcmp(argv[i], "-PH")) PIPEHT = 1;
    else if (!strcmp(argv[i], "-PH2")) PIPEHT = 2;
    else if (!strcmp(argv[i], "-PX")) EXCLSIB = 1;
    else if (!strcmp(argv[i], "-PXP")) EXCLSIB = 2;
    else if (!strcmp(argv[i], "-PX0")) EXCLSIB = 3;
    else if (!strcmp(argv[i], "-PF")) PROFK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-SM")) SM = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMS")) SMSTRESS = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMB")) SMNB = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMTS")) SMTS = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-SMF")) SMF = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMW")) SMWNEW = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMP")) SMPRE = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-SMPS")) SMPS = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-SMPK")) SMPK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PI")) PIPEIDLE = atof(argv[++i]);
    else if (!strcmp(argv[i], "-TF")) { TEAMF = atoi(argv[++i]); TEAMFS = atoi(argv[++i]); }
    else if (!strcmp(argv[i], "-PN")) { PNP = strtoul(argv[++i], 0, 10); PNK = strtoull(argv[++i], 0, 10); }
    else if (!strcmp(argv[i], "-PNL")) PNK_LO = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PT")) PIPEPROF = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PW")) PIPEFIRST = 0;     // workers get the cores next to the main thread, stages after
    else if (!strcmp(argv[i], "-T")) TEAM = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-R")) RESERVE = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-TL")) TEAMLO = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-TH")) TEAMHI = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-V")) { VERB = 1; PROFK = 0; }
    else if (!strcmp(argv[i], "-P")) PIN = 0;
    else if (!strcmp(argv[i], "-B")) SYNCPOW = 1;
    else if (!strcmp(argv[i], "-N")) ALLPOW = 1;
    else if (!strcmp(argv[i], "-S")) { SPLO = strtoull(argv[++i], 0, 10); SPHI = strtoull(argv[++i], 0, 10); }
    else if (!strcmp(argv[i], "-A")) PADD = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-W")) WTHK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-WD")) { char *q = argv[++i];
      while (*q && WDN < 32) { WDK[WDN] = strtoull(q, &q, 10); if (*q != ':') { fprintf(stderr, "-WD: K:t[,K:t...]\n"); return 2; } WDT[WDN++] = (int)strtol(q + 1, &q, 10); if (*q == ',') q++; } }
    else if (!strcmp(argv[i], "-WA")) { WARATE = atof(argv[++i]); WAFILE = argv[++i]; }
    else if (!strcmp(argv[i], "-WAF")) { WAFRAC = atof(argv[++i]); if (!(WAFRAC > 0 && WAFRAC <= 1)) { fprintf(stderr, "-WAF: a fraction of the window in (0, 1]\n"); return 2; } }
    else if (!strcmp(argv[i], "-TB")) { TBLO = strtoull(argv[++i], 0, 10); TBHI = strtoull(argv[++i], 0, 10); }
    else if (!strcmp(argv[i], "-TBS")) TBS = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-TBQ")) TBQ = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-D")) { char *t = strdup(argv[++i]); for (char *q = strtok(t, ","); q && NDIRS < 64; q = strtok(0, ",")) DIRS[NDIRS++] = q; }
    else if (!strcmp(argv[i], "-M")) RAMK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-PBP")) PBPK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-GPU")) { GPU_KMIN = strtoull(argv[++i], 0, 10); if (GPU_KMIN == 1) GPU_KMIN = 65536; }   // -GPU 1: the default 65536
    else if (!strcmp(argv[i], "-GPU_VRAM")) GPU_VRAM_GB = atof(argv[++i]);
    else if (!strcmp(argv[i], "-RF")) RFFTK = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-RFL")) RFFTK_LO = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-O")) OOCTH = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-Q")) PRIME = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-nodirect")) DIRECT = 0;
    else if (!strcmp(argv[i], "-C")) CKPT = 1;
    else if (!strcmp(argv[i], "-DSUM")) DSUMS = 1;   // [DISK] sums: values at the disk depths stay sums of addends (no adds); the default
    else if (!strcmp(argv[i], "-NOSUM")) DSUMS = 0;  // [DISK] the node adds at the disk depths, as before sums
    else if (!strcmp(argv[i], "-DS")) DSMALL = strtoull(argv[++i], 0, 10);   // was -Z until the certificate took that letter and shadowed it
    else if (!strcmp(argv[i], "-K")) CHKMIN = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-plan")) PLANONLY = 1;
    else if (!strcmp(argv[i], "-XB")) { double g = atof(argv[++i]); RAM_BUDGET = g > 0 ? g * 1e9 : -1; }   // -XB 0: no budget
    else if (!strcmp(argv[i], "-pretest")) PRE_K = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-multest")) { MT_AN = strtoull(argv[++i], 0, 10); MT_BN = strtoull(argv[++i], 0, 10); }
    else if (!strcmp(argv[i], "-preL")) PRE_L = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-preth")) PRE_TH = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-Q2")) PRIME2 = r_random_prime(strtoull(argv[++i], 0, 10));
    else if (!strcmp(argv[i], "-HK")) BHAT_D = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-HX")) { char *t = strdup(argv[++i]); for (char *q = strtok(t, ","); q; q = strtok(0, ",")) { int d = atoi(q); if (d >= 0 && d < 64) BHAT_NO |= 1ull << d; } free(t); }   // [DISK] depths not cached
    else if (!strcmp(argv[i], "-XT")) TILE_MIN = (size_t)(atof(argv[++i]) * 1024);   // [DISK] disk products' tile floor in KB (in RAM), default 256 (was -TK; -TK K S is PIPE's team option)
    else if (!strcmp(argv[i], "-XR")) RAMST_GB = atof(argv[++i]);   // [DISK] RAM (GB) for disk products' transform stores, deepest depth first
    else if (!strcmp(argv[i], "-H")) BHAT_GB = atof(argv[++i]);
    else if (!strcmp(argv[i], "-U")) DISK_BUDGET = atof(argv[++i]) * 1e12;
    else if (!strcmp(argv[i], "-X")) OOCMEM = (size_t)(atof(argv[++i]) * 1e9);
    else if (!strcmp(argv[i], "-I")) THROTTLE = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-J")) DADDTH = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-drop")) { if (NDROP < 16) DROP[NDROP++] = argv[++i]; else ++i; }
    else if (!strcmp(argv[i], "-addbench")) ADDBENCH = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-r")) CKPT = RESUME = 1;
    else if (!strcmp(argv[i], "-G")) DLOG = fopen(argv[++i], "a");
    else if (argv[i][0] != '-') N = 1ULL << atoi(argv[i]);
    else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
  }
  ll2_init();
  if (GPU_KMIN) {
#ifdef USE_CUDA
    if (gpu_ntt_init(0) < 0) { fprintf(stderr, "-GPU: no GPU available (gpu_ntt_init failed): products stay on the CPU\n"); GPU_KMIN = 0; }
    else {
      GPU_ON = 1;
      GPU_VRAM_CAP = GPU_VRAM_GB >= 0 ? GPU_VRAM_GB * 1e9 : 0.7 * (double)gpu_ntt_vram_free();
      if (VERB) fprintf(stderr, "gpu: products and cached transforms at K >= %lu; transform cache in VRAM up to %.2f GB of %.2f GB free\n",
                        (unsigned long)GPU_KMIN, GPU_VRAM_CAP / 1e9, gpu_ntt_vram_free() / 1e9);
    }
#else
    fprintf(stderr, "-GPU: this binary was built without USE_CUDA (make USE_CUDA=1 or USE_CUDA_STUB=1): ignored\n"); GPU_KMIN = 0;
#endif
  }
  if (getenv("HYDRA_FAULT")) FAULT_D = atoi(getenv("HYDRA_FAULT"));
  if (SM && getenv("SMDEBUG")) { pthread_t t; pthread_create(&t, 0, sm_watchdog, 0); pthread_detach(t); }
  if (PRIME == 0) { uint64_t seed = (uint64_t)time(0) ^ ((uint64_t)getpid() << 32); FILE *f = fopen("/dev/urandom", "rb"); if (f) { if (fread(&seed, 8, 1, f) != 1) seed ^= 1; fclose(f); } PRIME = r_random_prime(seed); }
  else if (PRIME == 1) PRIME = 0;            /* -Q 1: checks off */
  else if (!r_isprime(PRIME)) PRIME = r_random_prime(PRIME);   /* -Q seed */
  if (PRIME) resid_init(&RC, PRIME);
  MAIN_TH = pthread_self();
  if (ADDBENCH) {     // -D dirs -addbench LIMBS: time one streamed disk add of two random numbers, nothing else running
    limb *x = xalloc(ADDBENCH), *y = xalloc(ADDBENCH);
    #pragma omp parallel for
    for (size_t i = 0; i < ADDBENCH; i++) { x[i] = i * 0x9e3779b97f4a7c15ull ^ (i >> 7); y[i] = ~x[i] ^ (i << 3); }
    double t0 = now(); dnum_t *a = dstore("ab_a", x, ADDBENCH), *b = dstore("ab_b", y, ADDBENCH); double t1 = now();
    dnum_t *c = dadd("ab_c", dv(a, 0, a->n), dv(b, 0, b->n), 0, 0, 0); double t2 = now();
    limb *z = xalloc(ADDBENCH + 2); dload(dv(c, 0, c->n), z); double t3 = now();
    double gb = ADDBENCH * 8 / 1e9;
    printf("addbench %.1f GB each: 2 stores %.2f s (%.1f GB/s), add %.2f s (%.1f GB/s moved), load %.2f s (%.1f GB/s)\n",
           gb, t1 - t0, 2 * gb / (t1 - t0), t2 - t1, 3 * gb / (t2 - t1), t3 - t2, gb / (t3 - t2));
    dnum_free(a); dnum_free(b); dnum_free(c); return 0;
  }
  TC = 1; for (int i = 0; i < TB; i++) TC *= 3;
  for (uint32_t r = 0; r <= TMASK; r++) { uint64_t t = r; for (int i = 0; i < TB; i++) t += t >> 1; TAB[r] = (uint32_t)t; }
  double t0 = now();
  // N = 64*K + rem: rem single steps first, on a 128-bit value
  uint64_t K = N / 64, rem = N % 64;
  u128 x0 = X; for (uint64_t i = 0; i < rem; i++) x0 += x0 >> 1;
  limb xin[2] = {(limb)x0, (limb)(x0 >> 64)}; size_t xn = norm(xin, 2);
  if (PIPEK) {
    if (!PIPEU) PIPEU = PIPEC;
    if (PIPEC < 1 || PIPEC > PIPE_MAXC || PIPEU % PIPEC || PIPEU > 256) { fprintf(stderr, "-PC must be 1..%d and -PU a multiple of it, at most 256\n", PIPE_MAXC); return 2; }
    PSLACK = PIPEC + 16;
  }
  if (M3) PSLACK += 64;                       // M3's length bounds (exact again once an add finishes) need a little room
  if (SM && (!PIPEK || M3 || PIPEA)) { fprintf(stderr, "-SM 1 needs the pipeline (-PK) and neither -M3 nor -PA\n"); return 2; }
  limb *out; size_t on;
  flint_set_num_threads(TH > 1 ? TH : 1);
  if (global_thread_pool_initialized) for (slong i = 0; i < global_thread_pool->length; i++) pthread_setname_np(global_thread_pool->tdata[i].pth, "flint");
  _flint_set_num_workers(0);
  if (MT_AN) { int rv = dmultest(); struct rusage ru; getrusage(RUSAGE_SELF, &ru); fprintf(stderr, "multest maxrss_mb=%.1f\n", ru.ru_maxrss / 1024.0); return rv; }
  if (PRE_K) { int rv = dpretest(); struct rusage ru; getrusage(RUSAGE_SELF, &ru); fprintf(stderr, "pretest maxrss_mb=%.1f\n", ru.ru_maxrss / 1024.0); return rv; }
  if (!K) { out = xalloc(xn + 2); memcpy(out, xin, xn * sizeof(limb)); on = xn; }
  else {
    plan(0, K);
    for (DD = 0; DD <= DEPTH && KMAX[DD] > RAMK; DD++) ;
    if (CERTTH && BL && !DD) { BLOUT = BL; BL = 0; }      // all in RAM: certify the whole run, report the low limbs
    SEG = CERTTH && BL && DD;
    mark(0, K, 128 - (x0 >> 64 ? __builtin_clzll((uint64_t)(x0 >> 64)) : 64 + __builtin_clzll((uint64_t)x0 | 1)), BL, 1);
    if (DD && !NDIRS) { fprintf(stderr, "disk depths need -D dir[,dir...]\n"); return 2; }
    if (DD && ALPHA != 0.5) { fprintf(stderr, "disk depths need -a 0.5\n"); return 2; }
    DD_ = DD;
    if (DD) dplen_plan();
    // [DISK] threads per disk product: an eighth of the cores (24 on the run box), not half. With the asynchronous
    // multiply a product's speed hardly follows its threads, and at 2^38 on the run box 76 threads per product (half,
    // lowered to the RAM budget) slowed the chain by 1.53x (546 s against 358 s; 357 s in RAM): up to four products at
    // once took the cores the chain's own threads need (session 7).
    if (DD && !OOCTH) { int nc = (int)sysconf(_SC_NPROCESSORS_ONLN); OOCTH = nc / 8 > 4 ? nc / 8 : 4; }   // dplan_check lowers it further if -XB requires
    if (!RAM_BUDGET) RAM_BUDGET = 0.4 * (double)sysconf(_SC_PHYS_PAGES) * (double)sysconf(_SC_PAGESIZE);
    if (DD) dplan_check();
    else if (PLANONLY) { fprintf(stderr, "no disk depths\n"); return 0; }
    RUN_N = N; RUN_X = X; RUN_BL = BL;
    if (CERTTH && !RESUME) { cert_random_primes(CERT_P); HAVE_CERTP = 1; }
    if (RESUME && (!DD || !man_load())) { fprintf(stderr, "resume: no manifest in %s\n", DD ? DIRS[0] : "(no disk depths)"); return 2; }
    if (RESUME && CERTTH && !HAVE_CERTP) { fprintf(stderr, "resume: the run was started without -Z, it cannot be certified\n"); return 2; }
    if (RESUME && !CERTTH && HAVE_CERTP) { fprintf(stderr, "resume: the run carries a certificate; resume with -Z\n"); return 2; }
    if (DLOG && !RESUME) { fprintf(DLOG, "%.3f start N %lu X %lu BL %zu RAMK %lu prime %lu\n", now(), (unsigned long)N, (unsigned long)X, BL, (unsigned long)RAMK, (unsigned long)PRIME); fflush(DLOG); }
    pthread_t pth; pthread_create(&pth, 0, pow_main, 0);
    if (SYNCPOW) pthread_join(pth, 0);
    // buffer bounds: input to A at depth d is at most inmax[d] limbs
    size_t inmax[MAXD + 1];
    inmax[0] = xn + 2;
    for (int d = 0; d <= DEPTH; d++) {
      size_t pmax = (size_t)(KMAX[d] * LOG2_3) + 3;
      size_t tmpn = KMAX[d] + (size_t)(KMAX[d] * LOG2_15) + 8 + PSLACK;
      if (d >= DD) TBUF[d] = xalloc(inmax[d] + pmax + 4);     // disk depths keep their buffers in files
      if (d >= DD - 1) TMP[d] = xalloc(tmpn);
      inmax[d + 1] = tmpn > KMAX[d] ? tmpn : KMAX[d];
    }
    // workers: the deepest (smallest K, most frequent hand-offs) sit next to the main thread (cpu 0)
    // cpus: one per physical core (first SMT sibling), main on the first. Spinning threads (main, spinning workers,
    // team and split helpers) must not outnumber the cores: teams shrink (6 -> 2), then the largest-K teams are
    // dropped until they fit. A team or split group stays inside one L3 group (CCX).
    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN), ccx = 8, cores[4096], ncore = 0;
    // only the cpus in our affinity mask (taskset): every pinned thread and the free set stay inside it
    cpu_set_t allow; CPU_ZERO(&allow);
    if (sched_getaffinity(0, sizeof allow, &allow) != 0) for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++) CPU_SET(c, &allow);
    #define ALLOWED(c) ((c) < CPU_SETSIZE && CPU_ISSET((c), &allow))
    { FILE *f = fopen("/sys/devices/system/cpu/cpu0/cache/index3/shared_cpu_list", "r"); int a, b;
      if (f) { if (fscanf(f, "%d-%d", &a, &b) == 2 && b > a) ccx = b - a + 1; fclose(f); } }
    static int sib[CPU_SETSIZE]; for (int c = 0; c < CPU_SETSIZE; c++) sib[c] = -1;   // the other SMT thread of each cpu
    for (int c = 0; c < ncpu && ncore < 4096; c++) {
      char pth[128]; snprintf(pth, sizeof pth, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", c);
      FILE *f = fopen(pth, "r"); int first = c, second = -1; char sep = 0;
      if (f) { if (fscanf(f, "%d%c%d", &first, &sep, &second) < 1) first = c; fclose(f); }
      if (second >= 0 && second < CPU_SETSIZE && c < CPU_SETSIZE) sib[c] = c == first ? second : first;
      if (first == c && ALLOWED(c)) cores[ncore++] = c;
    }
    #define SIBOF(c) ((c) >= 0 && (c) < CPU_SETSIZE && sib[c] >= 0 && ALLOWED(sib[c]) ? sib[c] : -1)
    if (ccx > ncore) ccx = ncore;
    int team[MAXD] = {0}, nspin = 1;
    // pipeline stages: S-1 spinning threads (B(r, PIPEK) needs pipe_stages_needed(c, PIPEK, PIPEK) chunks)
    if (PIPEK && !PIPES) PIPES = pipe_stages_needed(PIPEC, PIPEK, PIPEK);
    int plead[1024] = {0}, pthr = PIPEK ? pipe_fold(PIPES, PGF ? PGF : 1 << 30, PGG, PGF2, PGG2, plead) : 1;
    if (PIPEK && PIPEM == 4 && PIPES > 1) pthr++;         // Stage-1B helper thread
    if (PIPEK) nspin += PIPEHT ? pthr / 2 : pthr - 1;     // stage threads (-PH: two per core; -PG: folded groups one each)
    // with the pipeline, depths whose parents are all at or below PIPEK only see truncated nodes: inline products
    #define WANTW(d) (!PIPEK || (d) == 0 || KMAX[(d) - 1] > PIPEK)
    if (SM) {                                  // -SM: every depth with SM or bottom nodes needs a worker; buffers
      int hw[MAXD] = {0}; for (int d = DEPTH; d >= DD; d--) hw[d] = KMAX[d] >= PARK && !is_leaf(KMAX[d]) && WANTW(d);
      if (!sm_setup(inmax, hw)) SM = 0;
    }
    if (WAFILE) wa_load(WAFILE);
    for (int d = DEPTH; d >= DD; d--) if (KMAX[d] >= WTHK) {          // -WD / -WA: threads per big product, by depth
      BIGT[d] = TBHI && KMAX[d] >= TBLO && KMAX[d] <= TBHI && KMAX[d] >= PREK;
      int t = 0; uint64_t kb = 0;
      for (int k = 0; k < WDN; k++) if (WDK[k] <= KMAX[d] && WDK[k] >= kb) kb = WDK[k], t = WDT[k];
      if (WAFILE) { int a = wa_pick(BIGT[d], KMAX[d]); if (a > 0) t = a; }
      if (!BIGT[d] && t > (int)WTH) t = (int)WTH;   // the pool: a worker has WTH - 1 helpers, flint_set_num_workers only lowers it
      if (!BIGT[d] && t > 8) t = 8;                 // and hp_mul_precomp takes at most 8 threads
      if (BIGT[d] && t > LL_TEAM_MAX) t = LL_TEAM_MAX;
      WTD[d] = t;
    }
    for (int d = DEPTH; d >= DD; d--) if (KMAX[d] >= PARK && !is_leaf(KMAX[d]) && WANTW(d)) {
      W[d].d = d; W[d].spin = !BLOCK && KMAX[d] < SPINK;
      if (!(UNPINW && !W[d].spin)) nspin += 1 + ((KMAX[d] >= SPLO && KMAX[d] <= SPHI && W[d].spin) ? 3 : 0);
      team[d] = TEAM > 1 && KMAX[d] >= TEAMLO && KMAX[d] <= TEAMHI && KMAX[d] >= PREK && !(RFFTK && KMAX[d] <= RFFTK && KMAX[d] >= RFFTK_LO) && W[d].spin && !BIGT[d];
    }
    // -TF n s: the n team depths with the smallest K (the first worker depths above the pipeline) get teams of s,
    // kept while the other teams shrink and drop; they shrink last
    int tsz = TEAM, tsd[MAXD] = {0}, fixd[MAXD] = {0}, nfix = 0;
    if (TEAMF) for (int d = DEPTH; d >= 0 && nfix < TEAMF; d--) if (team[d]) { tsd[d] = TEAMFS > LL_TEAM_MAX ? LL_TEAM_MAX : TEAMFS; fixd[d] = 1; nfix++; }
    for (;;) {
      int need = nspin; for (int d = 0; d <= DEPTH; d++) if (team[d]) need += (tsd[d] ? tsd[d] : tsz) - 1;
      if (need <= ncore - RESERVE) break;          // leave cores for the power thread and FLINT's pool
      if (tsz > 2) { tsz--; continue; }
      int dd = -1; for (int d = 0; d <= DEPTH; d++) if (team[d] && !tsd[d]) { dd = d; break; }     // smallest depth = largest K
      if (dd >= 0) { team[dd] = 0; continue; }
      int sh = 0; for (int d = 0; d <= DEPTH; d++) if (team[d] && tsd[d] > 2) { tsd[d]--; sh = 1; break; }
      if (sh) continue;
      for (int d = 0; d <= DEPTH; d++) if (team[d]) { dd = d; break; }
      if (dd < 0) break;
      team[dd] = 0;
    }
    for (int d = 0; d <= DEPTH; d++) if (team[d] && !tsd[d]) tsd[d] = (TKK && KMAX[d] >= TKK && TKS >= 2 && TKS < tsz) ? TKS : tsz;
    int next = 1, pcpu[1024];
    // before pinning the main thread: create OpenMP's pool (it inherits the creator's affinity), and note every
    // cpu but the main thread's for the disk product threads
    #pragma omp parallel
    { if (omp_get_thread_num() != 0) pthread_setname_np(pthread_self(), "omp"); }
    CPU_ZERO(&ALLBUT0); for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++) if (c != cores[0] && !(EXCLSIB && c == SIBOF(cores[0])) && ALLOWED(c)) CPU_SET(c, &ALLBUT0);
    HAVE_ALLBUT0 = PIN && ncpu > 1;
    pin_to(cores[0]); MYSPIN = PIN;
    // stage j's cpu; -PH: even stages on the SMT sibling of the stage before them (neighbours share a core)
    // -PH2: stage 1 on the main thread's sibling (the stage 0 <-> 1 loop inside one core), then pairs (2, 3), (4, 5) ...
    #define STAGECPU(j) (PIPEHT == 2 && (j) == 1 && SIBOF(cores[0]) >= 0 ? SIBOF(cores[0]) : \
                         PIPEHT && (j) > 1 && (j) % 2 == (PIPEHT == 2) && SIBOF(pcpu[(j) - 2]) >= 0 ? SIBOF(pcpu[(j) - 2]) : \
                         next < ncore ? cores[next++] : -1)
    if (PIPEK && PIPEFIRST) { for (int j = 1; j < PIPES; j++) pcpu[j - 1] = plead[j] ? STAGECPU(j) : -1; if (PIPEM == 4 && PIPES > 1) pcpu[PIPES - 1] = next < ncore ? cores[next++] : -1; }
    for (int d = DEPTH; d >= DD; d--) if (KMAX[d] >= PARK && !is_leaf(KMAX[d]) && WANTW(d)) {
      int sp = KMAX[d] >= SPLO && KMAX[d] <= SPHI && W[d].spin;
      int ts = tsd[d], tm = team[d] && ts > 1;
      int grp = tm ? ts : sp ? 4 : 1;
      if (grp > 1 && grp <= ccx && next % ccx + grp > ccx) next += ccx - next % ccx;   // keep the group inside one CCX
      if (next + grp > ncore) tm = 0, grp = sp ? 4 : 1;
      W[d].cpu = (UNPINW && !W[d].spin && !tm && !sp) ? -1 : next < ncore ? cores[next++] : -1;
      if (tm) { int cp[LL_TEAM_MAX]; cp[0] = W[d].cpu; for (int i = 1; i < ts && i < LL_TEAM_MAX; i++) cp[i] = cores[next++]; TEAMS[d] = ll_team_new(ts, cp, fixd[d] ? 1L << 24 : 0); }
      else if (BIGT[d]) {          // -TB: a napping team; helpers unpinned (their cpu set is the free set, below), nap after ~256 pauses
        int bs = WTD[d] ? WTD[d] : TBS; if (bs > LL_TEAM_MAX) bs = LL_TEAM_MAX;
        if (bs >= 2) { int cp[LL_TEAM_MAX]; for (int i = 0; i < LL_TEAM_MAX; i++) cp[i] = -1; TEAMS[d] = ll_team_new(bs, cp, 1L << 8); if (TBQ >= 0) ll_team_set_flat(TEAMS[d], TBQ); }
        else BIGT[d] = 0;
      }
      if (sp) {
        helper_t *H = aligned_alloc(64, 3 * sizeof(helper_t)); memset(H, 0, 3 * sizeof(helper_t));
        size_t zl = (size_t)(KMAX[d] * LOG2_3) + inmax[d] + 8;
        W[d].zb[0] = xalloc(zl); W[d].zb[1] = xalloc(zl); W[d].h = H;
        for (int i = 0; i < 3; i++) { H[i].cpu = next < ncore ? cores[next++] : -1; pthread_t t; pthread_create(&t, 0, helper_main, &H[i]); }
      }
      pthread_create(&W[d].th, 0, worker_main, &W[d]); HASW[d] = 1;
    }
    if (PIPEK && !PIPEFIRST) { for (int j = 1; j < PIPES; j++) pcpu[j - 1] = plead[j] ? STAGECPU(j) : -1; if (PIPEM == 4 && PIPES > 1) pcpu[PIPES - 1] = next < ncore ? cores[next++] : -1; }
    if (PIPEK) {
      if (!PIN) for (int j = 1; j <= PIPES; j++) pcpu[j - 1] = -1;
      PIPE = pipe_new_fold(PIPES, PIPEC, PIPEM, pcpu, PGF ? PGF : 1 << 30, PGG, PGF2, PGG2);
      if (PIPEIDLE >= 0) pipe_set_idle(PIPE, PIPEIDLE);
      if (PIPEEARLY) pipe_set_early(PIPE, PIPEEARLY);
      if (VERB) fprintf(stderr, "pipeline: K <= %lu, c %d, mode %d, %d stages on %d threads, splits in units of %lu, %s nodes\n", (unsigned long)PIPEK, PIPEC, PIPEM, PIPES, pthr,
                        (unsigned long)PIPEU, PIPEA ? "whole (when they fit)" : "B(r, K)");
      if (VERB) { fprintf(stderr, "stage cpus (main %d, sibling %d):", cores[0], SIBOF(cores[0])); for (int j = 1; j < PIPES; j++) fprintf(stderr, " %d", pcpu[j - 1]); if (PIPEM == 4 && PIPES > 1) fprintf(stderr, " s1b:%d", pcpu[PIPES - 1]); fprintf(stderr, "\n"); }
    }
    // keep the chain's OpenMP pool (streamed adds/loads/stores) and the disk product threads off the cores where
    // workers and team helpers spin: sharing those cores left the adds runnable but not running (~10x slower)
    int ccpu[64], ncc = 0;
    if (PIN) {
      cpu_set_t fr; CPU_ZERO(&fr); int nf = 0;
      static char usedc[CPU_SETSIZE]; memset(usedc, 0, sizeof usedc);
      for (int k = 0; k < next && k < ncore; k++) usedc[cores[k]] = 1;
      if (PIPEK) for (int j = 1; j <= PIPES; j++) if ((j < PIPES || (PIPEM == 4 && PIPES > 1)) && pcpu[j - 1] >= 0 && pcpu[j - 1] < CPU_SETSIZE) usedc[pcpu[j - 1]] = 1;
      if (EXCLSIB == 1) {
        for (int c = 0; c < CPU_SETSIZE; c++) if (usedc[c] == 1 && SIBOF(c) >= 0 && !usedc[SIBOF(c)]) usedc[SIBOF(c)] = 2;
      } else if (EXCLSIB == 2) {
        if (SIBOF(cores[0]) >= 0 && !usedc[SIBOF(cores[0])]) usedc[SIBOF(cores[0])] = 2;
        if (PIPEK) for (int j = 1; j <= PIPES; j++) if ((j < PIPES || (PIPEM == 4 && PIPES > 1)) && pcpu[j - 1] >= 0 && pcpu[j - 1] < CPU_SETSIZE && SIBOF(pcpu[j - 1]) >= 0 && !usedc[SIBOF(pcpu[j - 1])]) usedc[SIBOF(pcpu[j - 1])] = 2;
      } else if (EXCLSIB == 3) {
        if (SIBOF(cores[0]) >= 0 && !usedc[SIBOF(cores[0])]) usedc[SIBOF(cores[0])] = 2;
      }
      for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++) { if (!ALLOWED(c) || usedc[c]) continue; CPU_SET(c, &fr); nf++; }
      // certificate checkers: prefer free CPUs on NUMA node 0 (same socket as main/stage 0), then highest free CPUs
      { cpu_set_t node0; CPU_ZERO(&node0); int have_n0 = 0;
        FILE *nf0 = fopen("/sys/devices/system/node/node0/cpulist", "r");
        if (nf0) {
          char buf[256];
          if (fgets(buf, sizeof buf, nf0)) {
            char *p = buf;
            while (*p) {
              int a = (int)strtol(p, &p, 10), b = a;
              if (*p == '-') { p++; b = (int)strtol(p, &p, 10); }
              for (int c = a; c <= b && c < CPU_SETSIZE; c++) if (c >= 0) { CPU_SET(c, &node0); have_n0 = 1; }
              if (*p == ',') p++; else break;
            }
          }
          fclose(nf0);
        }
        if (have_n0) {
          for (int c = ncpu - 1; c >= 0 && ncc < CERTTH && ncc < 64 && nf > CERTTH - ncc; c--)
            if (CPU_ISSET(c, &node0) && CPU_ISSET(c, &fr)) { ccpu[ncc++] = c; CPU_CLR(c, &fr); nf--; }
        }
        for (int c = ncpu - 1; c >= 0 && ncc < CERTTH && ncc < 64 && nf > CERTTH - ncc; c--)
          if (CPU_ISSET(c, &fr)) { ccpu[ncc++] = c; CPU_CLR(c, &fr); nf--; }
      }
      if (DCPUS > 0 && DD && nf > DCPUS) {   // [DISK] hard split: the highest DCPUS free cpus (below the checkers) for the disk side
        cpu_set_t dk; CPU_ZERO(&dk); int nd = 0;
        for (int c = ncpu - 1; c >= 0 && nd < DCPUS; c--) if (CPU_ISSET(c, &fr)) { CPU_SET(c, &dk); CPU_CLR(c, &fr); nd++; nf--; }
        DISKSET = dk; HAVE_DISKSET = 1; ooc_io_cpus(&dk);
        if (VERB) { int lo = -1, hi = -1; for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++) if (CPU_ISSET(c, &dk)) { if (lo < 0) lo = c; hi = c; }
                    fprintf(stderr, "disk products and I/O on %d cpus (%d-%d), the chain side on the other %d free cpus%s\n", nd, lo, hi, nf, nf < 8 ? " (fewer than 8)" : ""); }
      } else if (DCPUS > 0 && VERB) fprintf(stderr, "-DC %d: not applied (%d free cpus, %d disk depths)\n", DCPUS, nf, DD);
      if (nf >= 16 || (EXCLSIB && nf > 0)) {
        ALLBUT0 = fr; HAVE_ALLBUT0 = 1;
        #pragma omp parallel
        { if (omp_get_thread_num() != 0) pthread_setaffinity_np(pthread_self(), sizeof fr, &fr); }
      }
      // workers without a core of their own (-UW, or more workers than cores) were created after main pinned itself
      // and so inherited its one-core mask: give them the free set (or every cpu but main's)
      for (int d = DEPTH; d >= DD; d--) if (HASW[d] && W[d].cpu < 0) {
        const cpu_set_t *ms = nf > 0 ? &fr : &ALLBUT0;
        pthread_setaffinity_np(W[d].th, sizeof *ms, ms);
      }
      for (int d = DEPTH; d >= DD; d--) if (BIGT[d] && TEAMS[d]) ll_team_set_affinity(TEAMS[d], nf > 0 ? &fr : &ALLBUT0);   // -TB helpers: the free set
      if ((EXCLSIB || HAVE_DISKSET) && nf > 0 && global_thread_pool_initialized)       // FLINT's pool (big products, big adds) too [DISK: and with -DC]
        for (slong i = 0; i < global_thread_pool->length; i++) pthread_setaffinity_np(global_thread_pool->tdata[i].pth, sizeof fr, &fr);
      if (VERB) fprintf(stderr, "chain pool and disk products on %d cpus free of spinning threads\n", nf);
    }
    if (VERB) { int nt = 0; for (int d = 0; d <= DEPTH; d++) nt += TEAMS[d] != 0;
      int nuw = 0; for (int d = 0; d <= DEPTH; d++) nuw += HASW[d] && W[d].cpu < 0;
      fprintf(stderr, "cpus %d, cores %d, ccx %d, spinning threads %d, teams %d of size %d, cores used %d, workers without a core %d\n", ncpu, ncore, ccx, nspin, nt, tsz, next, nuw);
      fprintf(stderr, "team sizes by K:"); for (int d = DEPTH; d >= 0; d--) if (TEAMS[d]) fprintf(stderr, " %lu:%d%s", (unsigned long)KMAX[d], ll_team_size(TEAMS[d]), BIGT[d] ? "n" : ""); fprintf(stderr, "\n");
      fprintf(stderr, "threads per big product by K (p pool: cached-transform products, uncached ones take %d; n napping team):", (int)WTH); for (int d = DEPTH; d >= DD; d--) if (KMAX[d] >= WTHK && HASW[d])
        fprintf(stderr, " %lu:%d%s", (unsigned long)KMAX[d], BIGT[d] && TEAMS[d] ? ll_team_size(TEAMS[d]) : WTD[d] ? WTD[d] : (int)WTH, BIGT[d] && TEAMS[d] ? "n" : "p");
      fprintf(stderr, "%s\n", WAFILE ? " (-WA)" : WDN ? " (-WD)" : ""); }
    if (CERTTH) {
      if (!HAVE_CERTP) { cert_random_primes(CERT_P); HAVE_CERTP = 1; }
      CERT = cert_new(CERT_P, CERTTH, ncc == CERTTH ? ccpu : 0);
      if (VERB) fprintf(stderr, "certificate: %d checker threads%s\n", CERTTH, ncc == CERTTH ? " on their own cpus" : " (unpinned)");
      if (PIPE) pipe_set_leafhook(PIPE, pipe_cert_hook, CERT);   // the pipeline's stage 0 logs one leaf per block
    }
    T_START = now() - t0;
    if (M3 && getenv("M3DEBUG")) { pthread_t wd; pthread_create(&wd, 0, m3_watchdog, 0); pthread_detach(wd); }
    if (!DD) {
      size_t ocap = xn + (size_t)(K * LOG2_15) + 8 + PSLACK;
      out = xalloc(ocap);
      on = A(0, xin, xn, K, out, BL);
      on = m3_drain(out, on);
    } else {
      dnum_t *x = man_get("X");
      if (!x) { x = dstore("x0", xin, xn); man_put("X", x); }
      cert_sum_t rcs; cert_zero(&rcs);
      dval_t rv = dA(0, dval1(dv(x, 0, x->n)), K, BL, "r", 0, &rcs);
      dnum_t *r = rv.a[0].d, *rsum = 0;
      if (rv.k > 1) { double ts = now(); r = rsum = dval_sum("rsum", &rv, BL); if (VERB) fprintf(stderr, "sums: the root's %d addends added up in %.2f s\n", rv.k, now() - ts); }
      if (CERT) dcert_final(r, &rcs, K, BL);
      on = r->n; if (BL && on > BL) on = BL;
      out = xalloc(on + 2);
      uint64_t rr = dload(dv(r, 0, on), out);       // with certificate segments the root's value can be longer than BL
      if (PRIME && on == r->n && rr != r->res) dfail("read residue (result)", r->name);
      on = norm(out, on);
      if (DLOG) { fprintf(DLOG, "%.3f done bits %zu low %016lx res %lu chain %016lx\n", now(), on ? on * 64 - __builtin_clzll(out[on - 1]) : 0, (unsigned long)(on ? out[0] : 0), (unsigned long)r->res, (unsigned long)CHAIN); fflush(DLOG); }
      for (int i = 0; i < NBH; i++) ooc_bhat_free(BH[i].h);
      CKPT = 0;                      // the run is over: clean up without rewriting the manifest each time
      while (NMAN) man_del(MAN[0].key, 0);
      if (rsum) dnum_free(rsum);
      if (DIRS[0]) { char fin[4200]; snprintf(fin, sizeof fin, "%s/manifest", DIRS[0]); unlink(fin); }
    }
    { double tj = now(); if (!SYNCPOW) pthread_join(pth, 0); T_JOIN = now() - tj; }
  }
  if (CERT && !DD) {   // certificate, all in RAM: x0 = A + (2/3)^(64K) out modulo every prime (the whole output, BL was set to 0)
    limb xc[2] = {(limb)x0, (limb)(x0 >> 64)}; uint64_t rin[CERT_NP], rout[CERT_NP], nl, st; cert_sum_t cs;
    double c0 = now(); cert_take(CERT, &cs); double c1 = now();
    cert_stats(CERT, &nl, &st);
    if (BL) fprintf(stderr, "certificate: not checked, the output is truncated (-b); %lu leaves logged\n", (unsigned long)nl);
    else {
      // the start H^(N mod 64)(X) is recomputed by the checker; the engine's own x0 must agree with it
      uint64_t sv[2]; int oks = cert_start(CERT, X, (unsigned)rem, sv, rin) && sv[0] == xc[0] && sv[1] == xc[1];
      cert_resid(CERT, out, on, rout);
      int okc = oks && cs.steps == 64 * K && cert_check(CERT, rin, rout, &cs);
      fprintf(stderr, "certificate: %s (%lu steps: the first %lu by the checker, %lu certified in %lu leaves, %d checker threads, chain waited %lu times, drain %.3f s)\n",
              okc ? "OK" : "FAILED", (unsigned long)N, (unsigned long)rem, (unsigned long)cs.steps, (unsigned long)nl, CERTTH, (unsigned long)st, c1 - c0);
      if (!okc) { fprintf(stderr, "INTEGRITY FAILURE: run certificate\n"); exit(3); }
    }
  }
  double t2 = now();
  struct rusage rt; getrusage(RUSAGE_THREAD, &rt);
  if (VERB) fprintf(stderr, "main thread: user %.3f sys %.3f s, voluntary cs %ld, involuntary cs %ld\n",
    rt.ru_utime.tv_sec + rt.ru_utime.tv_usec * 1e-6, rt.ru_stime.tv_sec + rt.ru_stime.tv_usec * 1e-6, rt.ru_nvcsw, rt.ru_nivcsw);
  if (BLOUT) BL = BLOUT;
  if (BL && on > BL) on = norm(out, BL);
  size_t bits = on ? on * 64 - __builtin_clzll(out[on - 1]) : 0;
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  { // processor time over all threads (owner's measure), and what the pipeline's stage threads did with theirs
    double cu = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6, cs = ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
    fprintf(stderr, "processor: user %.1f s, sys %.1f s, %.1f cores on average over %.3f s; peak RSS %.1f GB; page faults %ld minor, %ld major\n", cu, cs, (cu + cs) / (t2 - t0 + 1e-9), t2 - t0, ru.ru_maxrss / 1048576.0, ru.ru_minflt, ru.ru_majflt);
    if (VERB) {   // processor by thread kind, from /proc (threads that already exited show as the remainder)
      const char *kinds[] = {"main", "pstage", "wteam", "thelp", "wbig", "wsmall", "flint", "omp", "power", "other"};
      double tk[10] = {0}, hz = (double)sysconf(_SC_CLK_TCK), sum = 0; pid_t me = getpid(); unsigned long csw[10][2] = {{0}};
      DIR *dd = opendir("/proc/self/task"); struct dirent *de;
      while (dd && (de = readdir(dd))) {
        if (de->d_name[0] == '.') continue;
        char pth[300], buf[512], nm[32] = ""; snprintf(pth, sizeof pth, "/proc/self/task/%s/comm", de->d_name);
        FILE *f = fopen(pth, "r"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
        snprintf(pth, sizeof pth, "/proc/self/task/%s/stat", de->d_name);
        f = fopen(pth, "r"); if (!f) continue;
        size_t len = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[len] = 0;
        char *q = strrchr(buf, ')'); if (!q) continue;
        unsigned long ut = 0, st = 0; int fld = 2;
        for (char *tok = strtok(q + 1, " "); tok; tok = strtok(0, " ")) { fld++; if (fld == 14) ut = strtoul(tok, 0, 10); if (fld == 15) { st = strtoul(tok, 0, 10); break; } }
        int k = atoi(de->d_name) == me ? 0 : 9;
        for (int i = 1; i < 9; i++) if (!strcmp(nm, kinds[i])) k = i;
        snprintf(pth, sizeof pth, "/proc/self/task/%s/status", de->d_name);
        if ((f = fopen(pth, "r"))) { char ln[256]; while (fgets(ln, sizeof ln, f)) {
            if (!strncmp(ln, "voluntary_ctxt_switches:", 24)) csw[k][0] += strtoul(ln + 24, 0, 10);
            else if (!strncmp(ln, "nonvoluntary_ctxt_switches:", 27)) csw[k][1] += strtoul(ln + 27, 0, 10); }
          fclose(f); }
        tk[k] += (ut + st) / hz; sum += (ut + st) / hz;
      }
      if (dd) closedir(dd);
      fprintf(stderr, "processor by thread kind (s):");
      for (int i = 0; i < 10; i++) fprintf(stderr, " %s %.1f", kinds[i], tk[i]);
      fprintf(stderr, " exited %.1f\n", cu + cs - sum);
      fprintf(stderr, "context switches by thread kind (voluntary/involuntary):");
      for (int i = 0; i < 10; i++) fprintf(stderr, " %s %lu/%lu", kinds[i], csw[i][0], csw[i][1]);
      fprintf(stderr, "\n");
    }
    { struct rusage rm; getrusage(RUSAGE_THREAD, &rm);
      fprintf(stderr, "main thread: setup before the recursion %.3f s, waiting for powers %.3f s (%ld times), final join of the power thread %.3f s, own page faults %ld\n", T_START, POWWAIT, NPOWWAIT, T_JOIN, rm.ru_minflt); }
    if (PIPE) {
      pipe_stage_stat_t st[1024]; int ns = PIPES < 1024 ? PIPES : 1024; pipe_stats(PIPE, st, ns);
      double b = 0, w = 0, id = 0, np = 0; for (int j = 1; j < ns; j++) { b += st[j].busy; w += st[j].wait; id += st[j].idle; np += st[j].nap; }
      fprintf(stderr, "pipeline: %d stages; stage threads 1..%d working %.1f s, spinning in nodes %.1f s, spinning between nodes %.1f s, napping %.1f s; "
              "stage 0 (main) in nodes %.1f s, of it leaf %.1f s, waiting %.1f s\n", PIPES, PIPES - 1, b, w, id, np, st[0].busy + st[0].wait, st[0].leaf, st[0].wait);
    }
  }
  printf("N=%llu bits=%zu mod4=%lu time=%.3f maxrss_mb=%.1f\n", (unsigned long long)N, bits, on ? (unsigned long)(out[0] & 3) : 0, t2 - t0, ru.ru_maxrss / 1024.0);
  if (VERB) fprintf(stderr, "checked RAM products: %lu (prime %lu)\n", (unsigned long)NCHK, (unsigned long)PRIME);
  if (VERB && DD) fprintf(stderr, "disk adds: %.1f GB in %.1f s (%.1f GB/s); background pauses %lu; phases: create %.1f s, loop %.1f s, carries %.1f s, norm %.1f s, %.0f chunks, team %.0f of max %d; thread-s read a %.0f, read b %.0f, compute %.0f, write %.0f\n", DSTAT_ADDB / 1e9, DSTAT_ADDT, DSTAT_ADDB / 1e9 / (DSTAT_ADDT + 1e-9), ooc_throttle_pauses(),
                         DADD_T[0], DADD_T[1], DADD_T[2], DADD_T[3], DADD_T[5], DADD_T[4], omp_get_max_threads(), DADD_IO[0], DADD_IO[1], DADD_IO[2], DADD_IO[3]);
  if (VERB && DD) mt_print();   // [DISK]
  if (VERB && DD) fprintf(stderr, "disk products: fewest threads %zu of %d, smallest per-thread buffers %.2f GB; RAM budget %.1f GB, peak held %.1f GB, %d waits; transform stores in RAM %.3g GB summed\n", DSTAT_THMIN == SIZE_MAX ? 0 : DSTAT_THMIN, OOCTH, DSTAT_MEMMIN == SIZE_MAX ? 0 : DSTAT_MEMMIN / 1e9, RAM_BUDGET / 1e9, RAM_PEAK / 1e9, RAM_WAITS, DSTAT_RAMST / 1e9);
  if (VERB && DD && DSUMS) fprintf(stderr, "sums: %zu node values kept as sums (no add), up to %zu addends\n", DSTAT_SUMKEPT, DSTAT_SUMMAX);
  if (VERB && DD) fprintf(stderr, "disk depths %d (RAMK %lu limbs): %zu products %.1f s (%.1f GB moved), adds %.1f s; cached 3^K transforms %zu built, %zu reused (%.1f GB); prime %lu\n",
                         DD, (unsigned long)RAMK, DSTAT_NMUL, DSTAT_MUL, DSTAT_BYTES / 1e9, DSTAT_ADD, NBHAT_BUILD, NBHAT_HIT, BHAT_USED / 1e9, (unsigned long)PRIME);
  if (VERB && DD) {
    unsigned long pb_bh = 0, pb_on = 0, pb_st = 0; double pb_t = 0; size_t pb_io = 0;
    ooc_pbp_stats(&pb_bh, &pb_on, &pb_st, &pb_t, &pb_io);
    if (pb_bh || pb_on || pb_st)
      fprintf(stderr, "ooc_pbp: %lu bhats built, %lu online-CRT products, %lu streaming-Cl products; %.1f s, %.1f GB I/O\n",
              pb_bh, pb_on, pb_st, pb_t, pb_io / 1e9);
  }
#ifdef USE_CUDA
  if (VERB && GPU_ON) {
    unsigned long gm = 0, gp = 0; double tt = 0, th = 0, tk = 0, td = 0; gpu_ntt_stats(&gm, &gp, &tt, &th, &tk, &td);
    fprintf(stderr, "gpu_ntt: %lu products, %lu transforms; %.3f s (h2d %.3f, kernels %.3f, d2h %.3f); %d cached powers (%.1f MB, %d in VRAM: %.1f MB); %lu products declined (CPU)\n",
            gm, gp, tt, th, tk, td, GPU_NPRE, GPU_PRE_BYTES / 1048576, GPU_NPRE_VRAM, GPU_VRAM_USED / 1048576, (unsigned long)atomic_load(&GPU_NDECL));
  }
  if (VERB && DD) {
    unsigned long ob = 0, om = 0, oc = 0, oo = 0; ooc_gpu_stats(&ob, &om, &oc, &oo);
    if (ob || om) fprintf(stderr, "ooc_gpu: %lu 3-prime transforms of powers built, %lu disk products (%lu in RAM CRT), %lu transform calls on the CPU fallback\n", ob, om, oo, oc);
  }
#endif
  if (VERB) {
    double ghz; { uint64_t c0 = ticks(); double s = now(); while (now() - s < 0.05); ghz = (ticks() - c0) / (now() - s) / 1e9; }
    fprintf(stderr, "precomp %.1f MB\ndepth  Kmax       nodes        inline_mul_s  add_s   worker_mul_s  main_wait_s  pipe_nodes  pipe_s  m3_wait_s  worker_add_s\n", PRE_BYTES / 1048576);
    for (int d = 0; d <= DEPTH; d++)
      fprintf(stderr, "%s%3d %12lu %12lu %10.3f %10.3f %10.3f %10.3f %12lu %10.3f %10.3f %10.3f\n", PW[d][0].pre ? "P" : PWGPU(d) ? "G" : PW[d][0].needed ? "n" : " ", d, (unsigned long)KMAX[d], (unsigned long)NNODE[d],
              CYC_MULI[d] / ghz / 1e9, CYC_ADD[d] / ghz / 1e9, W[d].cyc_mul / ghz / 1e9, W[d].cyc_wait / ghz / 1e9, (unsigned long)NPIPE[d], CYC_PIPE[d] / ghz / 1e9,
              CYC_M3W[d] / ghz / 1e9, W[d].cyc_add / ghz / 1e9);
    if (SM) sm_report(ghz);
    if (ll_team_prof) {     // -TP: the team products' phases, us per product (helpers: latest/mean start after the post, longest share, latest end)
      double u = 1e-3 / ghz; static const char *ph[3] = {"residues", "transforms", "CRT"};
      for (int d = 0; d <= DEPTH; d++) if (TEAMS[d]) {     // next2: -SM jobs do not count in nmul (the old path's products)
        ll_team_stats_t S; ll_team_stats(TEAMS[d], &S); if (!S.n) continue; double n = (double)S.n, nm = W[d].nmul ? (double)W[d].nmul : 1;
        fprintf(stderr, "team d%d K=%lu size %d: %lu team products of %lu; worker per product %.2f us, of it in the team product %.2f us, overhang %.2f us; "
                "hand-over %.2f us; hand-back %.2f us (%lu times main was waiting); posts finding sleepers %lu/%lu/%lu, leader yields %lu; range CRT %lu, flat %lu\n",
                d, (unsigned long)KMAX[d], ll_team_size(TEAMS[d]), S.n, (unsigned long)W[d].nmul, W[d].cyc_mul * u / nm, S.tot * u / n, S.ovh * u / n,
                W[d].cyc_hand * u / nm, W[d].nback ? W[d].cyc_back * u / W[d].nback : 0, (unsigned long)W[d].nback, S.sleepers[0], S.sleepers[1], S.sleepers[2], S.yields, S.nrange, S.nflat);
        for (int p = 0; p < 3; p++)
          fprintf(stderr, "  %-10s set-up %.2f  leader share %.2f  leader waits %.2f  helpers start %.2f/%.2f  longest share %.2f  last end %.2f\n", ph[p],
                  S.set[p] * u / n, S.lead[p] * u / n, S.wait[p] * u / n, S.hlat[p] * u / n, S.hlat_avg[p] * u / n, S.hwork[p] * u / n, S.hend[p] * u / n);
        fprintf(stderr, "  longest %.1f us; products by length (us from: count):", S.max * u);
        for (int b = 0; b < 64; b++) if (S.hist[b]) fprintf(stderr, " %.1f:%lu", ll_team_bucket_lo(b) * u, S.hist[b]);
        fprintf(stderr, "; last to finish (thread: phases):");
        for (int i = 0; i < ll_team_size(TEAMS[d]); i++) fprintf(stderr, " %d:%lu", i, S.last[i]);
        fprintf(stderr, "\n");
      }
    }
  }
#ifdef USE_CUDA
  { int any = GPU_ON; for (int i = 0; i < NPOW; i++) if (POW[i].gpre) { gpu_precomp_free(POW[i].gpre); POW[i].gpre = 0; any = 1; }
    if (any || getenv("OOC_GPU")) gpu_ntt_shutdown(); }
#endif
  if (outf) {
    FILE *f = fopen(outf, "wb");
    size_t nb = on * 8; const unsigned char *b = (const unsigned char *)out;   // little-endian host
    while (nb && !b[nb - 1]) nb--;
    fwrite(b, 1, nb, f); fclose(f);
  }
  return 0;
}
