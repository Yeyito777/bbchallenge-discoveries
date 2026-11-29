// LOWLEVEL: hp_mul_precomp_team = ENGINE's hp_mul_precomp (hp_mul.c, included verbatim for its static internals)
// with FLINT's futex thread pool replaced by a small spinning team, so mid-size products (a few hundred to a few
// thousand limbs, 10-300 us) can be split over threads: residues by coefficient range, transforms by prime,
// CRT by coefficient range. Same phases and arithmetic as hp_mul_precomp, so the product is bit-identical.
#define _GNU_SOURCE
#include "hp_mul.c"           /* ENGINE: -Ifftp; here: -Ieng */
#include "hp_team.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <x86intrin.h>
static inline void tm_relax(void) { _mm_pause(); }
#else
static inline void tm_relax(void) { __asm__ volatile("yield"); }
#endif

typedef struct { void (*fn)(void *); void *arg; char pad[48]; } tm_job_t;
struct ll_team {
  int n;
  _Atomic unsigned gen; char p0[60];
  _Atomic int done; char p1[60];
  _Atomic int sleeping; char p2[60];
  tm_job_t job[LL_TEAM_MAX];
  pthread_t th[LL_TEAM_MAX];
  long spin;
};
typedef struct { ll_team_t *t; int i; int cpu; } tm_arg_t;
static tm_arg_t TM_ARGS[64][LL_TEAM_MAX]; static int TM_NT;

static void *tm_main(void *v) {
  tm_arg_t *a = v; ll_team_t *t = a->t; int i = a->i;
  if (a->cpu >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(a->cpu, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  unsigned last = 0;
  for (;;) {
    long k = 0; unsigned g;
    while ((g = atomic_load_explicit(&t->gen, memory_order_acquire)) == last) {
      if (++k < t->spin) tm_relax();
      else { atomic_fetch_add(&t->sleeping, 1); syscall(SYS_futex, &t->gen, FUTEX_WAIT_PRIVATE, last, NULL, NULL, 0); atomic_fetch_sub(&t->sleeping, 1); k = 0; }
    }
    last = g;
    tm_job_t *j = &t->job[i];
    if (j->fn) j->fn(j->arg);
    atomic_fetch_add_explicit(&t->done, 1, memory_order_release);
  }
  return 0;
}

ll_team_t *ll_team_new(int n, const int *cpus, long spin) {
  if (n < 1) n = 1; if (n > LL_TEAM_MAX) n = LL_TEAM_MAX;
  ll_team_t *t = flint_aligned_alloc(64, sizeof *t); memset(t, 0, sizeof *t);
  t->n = n; t->spin = spin > 0 ? spin : (1L << 16);   // ~1-3 ms of pause before a helper sleeps
  int s = TM_NT++;
  for (int i = 1; i < n; i++) {
    TM_ARGS[s][i] = (tm_arg_t){t, i, cpus ? cpus[i] : -1};
    pthread_create(&t->th[i], 0, tm_main, &TM_ARGS[s][i]);
  }
  return t;
}
int ll_team_size(const ll_team_t *t) { return t ? t->n : 1; }

// run fn(args + i*stride) for i in [0, m), m <= t->n; job 0 on the caller
static void tm_run(ll_team_t *t, void (*fn)(void *), void *args, size_t stride, int m) {
  if (m <= 1 || !t) { if (m >= 1) fn(args); return; }
  for (int i = 1; i < t->n; i++) { t->job[i].fn = i < m ? fn : NULL; t->job[i].arg = (char *)args + i * stride; }
  atomic_store_explicit(&t->done, 0, memory_order_relaxed);
  atomic_fetch_add_explicit(&t->gen, 1, memory_order_release);
  if (atomic_load_explicit(&t->sleeping, memory_order_relaxed)) syscall(SYS_futex, &t->gen, FUTEX_WAKE_PRIVATE, 64, NULL, NULL, 0);
  fn(args);
  for (long k = 0; atomic_load_explicit(&t->done, memory_order_acquire) != t->n - 1; k++) { if (k < 4096) tm_relax(); else sched_yield(); }
}

void hp_mul_precomp_team(ulong *z, const ulong *a, ulong an, const hp_precomp_t *M, ll_team_t *team, int nth)
{
    mpn_ctx_struct *R = hp_ctx();
    ulong bits = M->bits, np = M->np, bn = M->bn, depth = M->depth, stride = M->stride;
    FLINT_ASSERT(an <= M->an_max);
    ulong zn = an + bn;
    ulong alen = n_cdiv(64*an, bits), blen = n_cdiv(64*bn, bits);
    ulong zlen = alen + blen - 1;
    ulong atrunc = n_round_up(alen, BLK_SZ);
    ulong ztrunc = n_round_up(zlen, BLK_SZ);
    ulong nthreads = (ulong)(nth > 0 ? nth : ll_team_size(team));
    if (nthreads > (ulong)ll_team_size(team)) nthreads = ll_team_size(team);
    if (nthreads < 1) nthreads = 1;

    if (hp_abuf_n < np*stride)
    {
        flint_aligned_free(hp_abuf);
        hp_abuf_n = np*stride;
        hp_abuf = (double *) flint_aligned_alloc(4096, hp_abuf_n*sizeof(double));
    }
    double *abuf = hp_abuf;
    mod_worker_struct wm[LL_TEAM_MAX];
    hp_fft_worker_struct wf[LL_TEAM_MAX > 8 ? LL_TEAM_MAX : 8];
    crt_worker_struct w[LL_TEAM_MAX];

    /* a -> residues, split by coefficient range */
    {
        ulong a_stop_easy = n_min(atrunc, (64*an - 33)/bits);
        ulong a_stop_hard = n_min(atrunc, (64*an + bits - 1)/bits);
        ulong rounding = (bits%8 == 0) ? 4 : (bits%4 == 0) ? 8 : 16;
        a_stop_easy &= -rounding;
        for (ulong i = 0; i < nthreads; i++)
        {
            mod_worker_struct *X = wm + i;
            memset(X, 0, sizeof(*X));
            X->to_ffts = (to_ffts_func) M->to_ffts; X->ffts = R->ffts; X->stride = stride;
            X->two_pow_tab = R->vec_two_pow_tab[n_cdiv(np, VEC_SZ) - 1];
            X->abuf = abuf; X->a = a; X->an = an; X->atrunc = atrunc;
            X->a_start_easy = n_round_up((i+0)*a_stop_easy/nthreads, rounding);
            X->a_stop_easy  = n_round_up((i+1)*a_stop_easy/nthreads, rounding);
            X->a_start_hard = (i + 1 == nthreads) ? a_stop_easy : atrunc;
            X->a_stop_hard  = (i + 1 == nthreads) ? a_stop_hard : atrunc;
            X->squaring = 1;    /* skip the b side */
        }
        tm_run(team, mod_worker_func, wm, sizeof wm[0], (int)nthreads);
    }
    /* transforms + pointwise products, by prime */
    {
        ulong nf = n_min(nthreads, np);
        for (ulong l = 0; l < np; l++)
        {
            hp_fft_worker_struct *X = wf + l;
            X->fctx = R->ffts + l; X->depth = depth; X->ztrunc = ztrunc; X->atrunc = atrunc;
            X->abuf = abuf + l*stride; X->bbuf = M->bbuf + l*stride;
            X->next = (l + nf < np) ? X + nf : NULL;
        }
        tm_run(team, hp_fft_worker_func, wf, sizeof wf[0], (int)nf);
    }
    /* CRT back, by coefficient range, then the overhang carries */
    {
        ulong n = R->crts[np-1].coeff_len;
        ulong end_easy = (zn >= n+1 ? zn - (n+1) : UWORD(0))*64/bits;
        end_easy &= -BLK_SZ;
        static from_ffts_func tab[8-4+1] = {_mpn_from_ffts_4, _mpn_from_ffts_5, _mpn_from_ffts_6, _mpn_from_ffts_7, _mpn_from_ffts_8};
        for (ulong l = 0; l < nthreads; l++)
        {
            crt_worker_struct* X = w + l;
            X->from_ffts = tab[np - 4]; X->z = z; X->zn = zn; X->zlen = zlen; X->fctxs = R->ffts;
            X->abuf = abuf; X->stride = stride; X->crts = R->crts; X->bits = bits;
            X->start_easy = n_round_up((l+0)*end_easy/nthreads, BLK_SZ);
            X->stop_easy  = n_round_up((l+1)*end_easy/nthreads, BLK_SZ);
            X->overhang = (l + 1 == nthreads) ? NULL : X->overhang_buffer;
        }
        tm_run(team, crt_worker_func, w, sizeof w[0], (int)nthreads);
        unsigned char cf = 0;
        slong nhandles = (slong)nthreads - 1;
        for (slong i = 1; i <= nhandles; i++)
        {
            ulong start = w[i].start_easy*bits/64;
            if (i == nhandles)
                cf = flint_mpn_add_inplace_c(z + start, zn - start, w[i - 1].overhang_buffer, n, cf);
            else
            {
                ulong stop = w[i].stop_easy*bits/64;
                if (stop > start)
                    cf = flint_mpn_add_inplace_c(z + start, stop - start, w[i - 1].overhang_buffer, n, cf);
                else
                    for (ulong k = 0; k < n; k++) w[i].overhang_buffer[k] = w[i - 1].overhang_buffer[k];
            }
        }
    }
}
