#define _GNU_SOURCE
// LOWLEVEL: hp_mul_precomp_team = ENGINE's hp_mul_precomp (hp_mul.c, included verbatim for its static internals)
// with FLINT's futex thread pool replaced by a small spinning team, so mid-size products (a few hundred to a few
// thousand limbs, 10-300 us) can be split over threads: residues by coefficient range, transforms by prime,
// CRT by coefficient range. Same phases and arithmetic as hp_mul_precomp, so the product is bit-identical.
// next2 (lane PIPE's merge of pipe 6a7fc93 into next + sums 5624ff3): SUMS's team_mul with the fused range sum
// (hp_mul_precomp_team_sum) and hp_team_sum, with PIPE's timers (-TP), flat teams (-TQ) and range CRT (-TC) on both the
// plain and the fused products.
#define _GNU_SOURCE
#include "hp_mul.c"           /* ENGINE: -Ifftp; here: -Ieng */
#include "hp_team.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>
#if defined(__x86_64__)
#include <x86intrin.h>
static inline void tm_relax(void) { _mm_pause(); }
static inline uint64_t tm_ticks(void) { return __rdtsc(); }
#else
static inline void tm_relax(void) { __asm__ volatile("yield"); }
static inline uint64_t tm_ticks(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
#endif
int ll_team_prof;
unsigned long ll_team_ticks(void) { return tm_ticks(); }

typedef struct { void (*fn)(void *); void *arg; uint64_t t0, t1; char pad[32]; } tm_job_t;   // t0, t1: the helper's share (ll_team_prof)
typedef struct {                   /* ll_team_flat: the product, written by the leader before the post */
  const ulong *a; ulong *z; const hp_precomp_t *M; mpn_ctx_struct *R; double *abuf;
  ulong an, nthreads, nf, bits, np, depth, stride, zn, zlen, atrunc, ztrunc, a_stop_easy, a_stop_hard, rounding, end_easy;
  unsigned e; uint64_t tp;
  ulong cb[LL_TEAM_MAX + 1];       /* ll_team_crt: CRT ranges */
  struct fuse_job_s *fj; int fm;   /* fused product (SUMS): thread i < fm runs fuse_fn(fj + i) as its residue share */
} tm_flat_t;
typedef struct { _Atomic unsigned e; char pad[60]; } tm_flag_t;
typedef struct { uint64_t t[6]; char pad[16]; } tm_ts_t;   /* a thread's phase marks (ll_team_prof) */
typedef struct { crt_worker_struct w; } __attribute__((aligned(64))) tm_crt_t;
struct ll_team;
typedef struct { struct ll_team *t; int i; char pad[52]; } tm_farg_t;
struct ll_team {
  int n;
  _Atomic unsigned gen; char p0[60];
  _Atomic int done; char p1[60];
  _Atomic int sleeping; char p2[60];
  tm_job_t job[LL_TEAM_MAX];
  pthread_t th[LL_TEAM_MAX];
  long spin;
  char p3[64];
  ll_team_stats_t S;               /* ll_team_prof: the leader's sums (one leader per team) */
  char p4[64];
  tm_flat_t F; char p5[64];        /* ll_team_flat */
  tm_flag_t arr[LL_TEAM_MAX];
  tm_ts_t ts[LL_TEAM_MAX];
  tm_crt_t cw[LL_TEAM_MAX];
  tm_farg_t fa[LL_TEAM_MAX];
  unsigned epoch;
  int flat;                        /* per team: -1 follows ll_team_flat, 0 hub, 1 flat (ll_team_set_flat) */
};
int ll_team_flat;
void ll_team_stats(const ll_team_t *t, ll_team_stats_t *s) { if (t) *s = t->S; else memset(s, 0, sizeof *s); }
void ll_team_stats_reset(ll_team_t *t) { if (t) memset(&t->S, 0, sizeof t->S); }
typedef struct { ll_team_t *t; int i; int cpu; } tm_arg_t;
static tm_arg_t TM_ARGS[64][LL_TEAM_MAX]; static int TM_NT;

static void tm_flat_fn(void *v);
static void *tm_main(void *v) {
  tm_arg_t *a = v; ll_team_t *t = a->t; int i = a->i;
  pthread_setname_np(pthread_self(), "thelp");      // processor accounting by thread kind (hydra -v)
  if (a->cpu >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(a->cpu, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  unsigned last = 0;
  for (;;) {
    long k = 0; unsigned g;
    while ((g = atomic_load_explicit(&t->gen, memory_order_acquire)) == last) {
      if (++k < t->spin) tm_relax();
      else { atomic_fetch_add(&t->sleeping, 1); { struct timespec ts_ = {0, 1000000}; syscall(SYS_futex, &t->gen, FUTEX_WAIT_PRIVATE, last, &ts_, NULL, 0); }   /* ENGINE: 1 ms backstop */ atomic_fetch_sub(&t->sleeping, 1); }   /* ENGINE: no k = 0, so an idle helper stays asleep (backstop wakes are not work) */
    }
    last = g;
    tm_job_t *j = &t->job[i];
    void (*f)(void *) = j->fn; void *arg = j->arg;     /* ll_team_flat: the leader may post the next product as soon as f has arrived */
    if (ll_team_prof) { j->t0 = tm_ticks(); if (f) f(arg); j->t1 = tm_ticks(); }
    else if (f) f(arg);
    if (f != tm_flat_fn) atomic_fetch_add_explicit(&t->done, 1, memory_order_release);   /* flat products are collected by their barriers */
  }
  return 0;
}

ll_team_t *ll_team_new(int n, const int *cpus, long spin) {
  if (n < 1) n = 1; if (n > LL_TEAM_MAX) n = LL_TEAM_MAX;
  ll_team_t *t = flint_aligned_alloc(64, sizeof *t); memset(t, 0, sizeof *t);
  t->n = n; t->spin = spin > 0 ? spin : (1L << 16);   // ~1-3 ms of pause before a helper sleeps
  t->flat = -1;
  for (int i = 0; i < LL_TEAM_MAX; i++) { t->fa[i].t = t; t->fa[i].i = i; }
  int s = TM_NT++;
  for (int i = 1; i < n; i++) {
    TM_ARGS[s][i] = (tm_arg_t){t, i, cpus ? cpus[i] : -1};
    pthread_create(&t->th[i], 0, tm_main, &TM_ARGS[s][i]);
  }
  return t;
}
int ll_team_size(const ll_team_t *t) { return t ? t->n : 1; }
void ll_team_set_flat(ll_team_t *t, int flat) { if (t) t->flat = flat; }
void ll_team_set_affinity(ll_team_t *t, const cpu_set_t *cs) { if (t) for (int i = 1; i < t->n; i++) pthread_setaffinity_np(t->th[i], sizeof *cs, cs); }

// run fn(args + i*stride) for i in [0, m), m <= t->n; job 0 on the caller; ph: the phase (0-2) for the timers, tm:
// the time of the previous mark (set-up = post - *tm; *tm = the time the leader saw every helper done)
static void tm_run(ll_team_t *t, void (*fn)(void *), void *args, size_t stride, int m, int ph, uint64_t *tm) {
  if (m <= 1 || !t) { if (m >= 1) fn(args); return; }
  int prof = ll_team_prof; uint64_t tp = prof ? tm_ticks() : 0;
  for (int i = 1; i < t->n; i++) { t->job[i].fn = i < m ? fn : NULL; t->job[i].arg = (char *)args + i * stride; }
  atomic_store_explicit(&t->done, 0, memory_order_relaxed);
  /* ENGINE fix: seq_cst + fence so the 'sleeping' load cannot pass the gen store (lost wake-up seen on arm64) */
  atomic_fetch_add_explicit(&t->gen, 1, memory_order_seq_cst);
  atomic_thread_fence(memory_order_seq_cst);
  int sl = atomic_load_explicit(&t->sleeping, memory_order_seq_cst);
  if (sl) syscall(SYS_futex, &t->gen, FUTEX_WAKE_PRIVATE, 64, NULL, NULL, 0);
  fn(args);
  uint64_t tl = prof ? tm_ticks() : 0; long ny = 0;
  for (long k = 0; atomic_load_explicit(&t->done, memory_order_acquire) != t->n - 1; k++) { if (k < 4096) tm_relax(); else { sched_yield(); ny++; } }
  if (prof && ph >= 0) {           /* ph < 0: not a product (team sums), no timers */
    uint64_t td = tm_ticks(), lmax = 0, lsum = 0, wmax = 0, emax = tl - tp; int last = 0;
    for (int i = 1; i < m; i++) {
      uint64_t a = t->job[i].t0 - tp, w = t->job[i].t1 - t->job[i].t0, e = t->job[i].t1 - tp;
      if ((int64_t)a < 0) a = 0;
      lsum += a; if (a > lmax) lmax = a; if (w > wmax) wmax = w; if (e > emax) emax = e, last = i;
    }
    t->S.last[last]++;
    ll_team_stats_t *S = &t->S;
    S->set[ph] += tp - *tm; S->lead[ph] += tl - tp; S->wait[ph] += td - tl; S->hlat[ph] += lmax; S->hlat_avg[ph] += lsum / (m - 1);
    S->hwork[ph] += wmax; S->hend[ph] += emax; S->sleepers[ph] += sl != 0; S->yields += ny;
    *tm = td;
  }
}

// SUMS lane, fused range sum: the team's residue pass sums the addends itself. Thread i owns limbs [L_i, L_i+1) of q
// (boundaries on coefficient boundaries, so its coefficients read only its own limbs): it sums that chunk of every
// slice into Q, converts its coefficients, and puts the chunk's carry c_i (worth c_i 2^(64 L_i+1)) into its own last
// coefficient as c_i 2^bits, a redundant coefficient. The top thread writes its carry into the top limb Q[L].
typedef struct fuse_s { const ulong *const *sp; const size_t *sl; int ns; ulong *Q; size_t L; ulong co[LL_TEAM_MAX]; size_t lc[LL_TEAM_MAX + 1]; int m; } fuse_t;
typedef struct fuse_job_s { mod_worker_struct X; fuse_t *F; int i; ulong bits, np; sd_fft_ctx_struct *ffts; char pad[64]; } fuse_job_t;
static ulong T2B[256][8]; static _Atomic int T2B_OK[256];     /* 2^bits mod p_l (the global context's primes), filled once */
static const ulong *two_bits(const sd_fft_ctx_struct *ffts, ulong bits, ulong np)
{
    if (!atomic_load_explicit(&T2B_OK[bits], memory_order_acquire))
    {
        for (ulong l = 0; l < 8; l++) T2B[bits][l] = nmod_pow_ui(2, bits, ffts[l].mod); (void)np;
        atomic_store_explicit(&T2B_OK[bits], 1, memory_order_release);
    }
    return T2B[bits];
}
static void fuse_fn(void *v)
{
    fuse_job_t *J = v; fuse_t *F = J->F; int i = J->i;
    size_t c0 = F->lc[i], c1 = F->lc[i + 1], top = i + 1 == F->m, e1 = top ? F->L : c1;
    ulong co = 0; int first = 1;
    if (e1 > c0)
    {
        for (int k = 0; k < F->ns; k++)
        {
            size_t e = F->sl[k] < e1 ? F->sl[k] : e1;
            if (e <= c0) continue;
            if (first) { memcpy(F->Q + c0, F->sp[k] + c0, (e - c0) * sizeof(ulong)); if (e < e1) memset(F->Q + e, 0, (e1 - e) * sizeof(ulong)); first = 0; }
            else co += mpn_add(F->Q + c0, F->Q + c0, e1 - c0, F->sp[k] + c0, e - c0);
        }
        if (first) memset(F->Q + c0, 0, (e1 - c0) * sizeof(ulong));
    }
    if (top) F->Q[F->L] = co, co = 0;
    F->co[i] = co;
    mod_worker_func(&J->X);
    if (co)
    {
        ulong j = J->X.a_stop_easy - 1;          /* this thread's last coefficient */
        const ulong *tb = two_bits(J->ffts, J->bits, J->np);
        for (ulong l = 0; l < J->np; l++)
        {
            sd_fft_ctx_struct *Q = J->ffts + l;
            ulong t = nmod_mul(co % Q->mod.n, tb[l], Q->mod);
            double *d = J->X.abuf + l*J->X.stride + j;
            *d = vec1d_reduce_to_pm1n(*d + (double)t, Q->p, Q->pinv);
        }
    }
}
static from_ffts_func tm_from_tab[8-4+1] = {_mpn_from_ffts_4, _mpn_from_ffts_5, _mpn_from_ffts_6, _mpn_from_ffts_7, _mpn_from_ffts_8};

/* ---- ll_team_crt: the CRT over coefficients [c0, c1) at any 16-coefficient boundary ---- */
int ll_team_crt;
/* _convert_block for block I's coefficients [j0, j1) only (multiples of 16) */
static void tm_convert_part(ulong *Xs, sd_fft_ctx_struct *Rffts, double *d, ulong dstride, ulong np, ulong I, ulong j0, ulong j1)
{
    for (ulong l = 0; l < np; l++)
    {
        vec4d p = vec4d_set_d(Rffts[l].p), pinv = vec4d_set_d(Rffts[l].pinv);
        double *x = sd_fft_ctx_blk_index(d + l*dstride, I);
        for (ulong j = j0; j < j1; j += 4*VEC_SZ)
        {
            vec4d x0 = vec4d_load(x + j + 0*VEC_SZ), x1 = vec4d_load(x + j + 1*VEC_SZ);
            vec4d x2 = vec4d_load(x + j + 2*VEC_SZ), x3 = vec4d_load(x + j + 3*VEC_SZ);
            x0 = vec4d_reduce_to_0n(x0, p, pinv); x1 = vec4d_reduce_to_0n(x1, p, pinv);
            x2 = vec4d_reduce_to_0n(x2, p, pinv); x3 = vec4d_reduce_to_0n(x3, p, pinv);
            vec4n_store_unaligned(Xs + l*BLK_SZ + j + 0*VEC_SZ, vec4d_convert_limited_vec4n(x0));
            vec4n_store_unaligned(Xs + l*BLK_SZ + j + 1*VEC_SZ, vec4d_convert_limited_vec4n(x1));
            vec4n_store_unaligned(Xs + l*BLK_SZ + j + 2*VEC_SZ, vec4d_convert_limited_vec4n(x2));
            vec4n_store_unaligned(Xs + l*BLK_SZ + j + 3*VEC_SZ, vec4d_convert_limited_vec4n(x3));
        }
    }
}
/* from_ffts_func signature; start_easy, stop_easy = c0, c1 (any multiples of 16; the last range ends at zlen and has
   overhang NULL). Each range zeroes and fills z words [c0*bits/64, c1*bits/64) (the last up to zn) and its overhang,
   coefficient by coefficient in increasing order, as _mpn_from_ffts does inside its blocks. */
#define TM_CRT(NP, N, M) \
static void tm_crt_##NP(ulong *z, ulong zn, ulong zlen, sd_fft_ctx_struct *Rffts, double *d, ulong dstride, \
                        crt_data_struct *Rcrts, ulong bits, ulong c0, ulong c1, ulong *overhang) \
{ \
    (void)zlen; ulong np = NP, n = N; \
    ulong zn_start = c0*bits/64, zn_stop = overhang ? c1*bits/64 : zn; \
    if (zn_stop > zn_start) memset(z + zn_start, 0, (zn_stop - zn_start)*sizeof(ulong)); \
    if (overhang) for (ulong k = 0; k < n; k++) overhang[k] = 0; \
    ulong Xs[BLK_SZ*NP]; \
    for (ulong b = c0/BLK_SZ; b*BLK_SZ < c1; b++) \
    { \
        ulong i0 = c0 > b*BLK_SZ ? c0 : b*BLK_SZ, i1 = c1 < (b+1)*BLK_SZ ? c1 : (b+1)*BLK_SZ; \
        tm_convert_part(Xs, Rffts, d, dstride, np, b, (i0 - b*BLK_SZ) & ~(ulong)15, n_round_up(i1 - b*BLK_SZ, 16)); \
        for (ulong i = i0; i < i1; i++) \
        { \
            ulong j = i - b*BLK_SZ, r[N + 1], t[N + 1], l = 0; \
            CAT3(_big_mul, N, M)(r, t, _crt_data_co_prime(Rcrts + np - 1, l, n), Xs[l*BLK_SZ + j]); \
            for (l++; l < np; l++) \
                CAT3(_big_addmul, N, M)(r, t, _crt_data_co_prime(Rcrts + np - 1, l, n), Xs[l*BLK_SZ + j]); \
            CAT(_reduce_big_sum, N)(r, t, crt_data_prod_primes(Rcrts + np - 1)); \
            ulong toff = (i*bits)/FLINT_BITS, tshift = (i*bits)%FLINT_BITS; \
            if (overhang == NULL) \
            { \
                if (toff >= zn) return; \
                if (toff + n < zn) CAT(_add_to_answer_easy, N)(z, r, zn, toff, tshift); \
                else CAT(_add_to_answer_hard, N)(z, r, zn, toff, tshift); \
            } \
            else if (n + toff < zn_stop) CAT(_add_to_answer_easy, N)(z, r, zn_stop, toff, tshift); \
            else \
            { \
                if (tshift == 0) r[n] = 0; \
                else \
                { \
                    r[n] = r[n-1] >> (64-tshift); \
                    for (ulong k = n; k >= 2; k--) r[k-1] = (r[k-1] << (tshift)) | (r[k-2] >> (64-tshift)); \
                    r[0] = r[0] << (tshift); \
                } \
                unsigned char cf = 0; ulong k = 0; \
                for (; k < zn_stop - toff; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]); \
                for (; k <= n; k++) cf = _addcarry_ulong(cf, overhang[k-(zn_stop-toff)], r[k], &overhang[k-(zn_stop-toff)]); \
            } \
        } \
    } \
}
TM_CRT(4, 4, 3)
TM_CRT(5, 4, 4)
TM_CRT(6, 5, 4)
TM_CRT(7, 6, 5)
TM_CRT(8, 7, 6)
#undef TM_CRT
static from_ffts_func tm_crt_tab[8-4+1] = {tm_crt_4, tm_crt_5, tm_crt_6, tm_crt_7, tm_crt_8};
/* range i = [c[i], c[i+1]): c[0] = 0, c[m] = zlen, inner bounds multiples of 16, none above E so the last range keeps at
   least n + 1 words below zn for the overhang carries */
static void tm_crt_bounds(ulong *c, ulong m, ulong zlen, ulong zn, ulong n, ulong bits)
{
    ulong E = zn > n + 1 ? (((zn - n - 1)*64/bits) & ~(ulong)15) : 0;
    if (E > zlen) E = zlen & ~(ulong)15;
    c[0] = 0;
    for (ulong i = 1; i < m; i++) { ulong b = n_round_up(i*zlen/m, 16); if (b > E) b = E; if (b < c[i-1]) b = c[i-1]; c[i] = b; }
    c[m] = zlen;
}

/* ll_team_flat: arrive with epoch e on our own line, then wait until threads [0, cnt) have arrived */
static inline void tm_arrive_wait(ll_team_t *t, int i, unsigned e, int cnt) {
  atomic_store_explicit(&t->arr[i].e, e, memory_order_release);
  for (int j = 0; j < cnt; j++) if (j != i) while ((int)(atomic_load_explicit(&t->arr[j].e, memory_order_acquire) - e) < 0) tm_relax();
}
/* one thread's product: its residues, its primes' transforms, its CRT range (the same shares hp_mul_precomp_team gives) */
static void tm_flat_fn(void *v) {
  tm_farg_t *fa = v; ll_team_t *t = fa->t; int i = fa->i; const tm_flat_t *F = &t->F;
  int prof = ll_team_prof; uint64_t *ts = t->ts[i].t;
  if (prof) ts[0] = tm_ticks();
  unsigned e = F->e; ulong m = F->nthreads, nf = F->nf, np = F->np, stride = F->stride;
  mpn_ctx_struct *R = F->R; double *abuf = F->abuf;
  if (F->fj) { if (i < F->fm) fuse_fn(F->fj + i); }   /* fused: this thread's limb chunk, summed and converted */
  else {
    mod_worker_struct X; memset(&X, 0, sizeof X);
    X.to_ffts = (to_ffts_func) F->M->to_ffts; X.ffts = R->ffts; X.stride = stride;
    X.two_pow_tab = R->vec_two_pow_tab[n_cdiv(np, VEC_SZ) - 1];
    X.abuf = abuf; X.a = F->a; X.an = F->an; X.atrunc = F->atrunc;
    X.a_start_easy = n_round_up((i+0)*F->a_stop_easy/m, F->rounding);
    X.a_stop_easy  = n_round_up((i+1)*F->a_stop_easy/m, F->rounding);
    X.a_start_hard = ((ulong)i + 1 == m) ? F->a_stop_easy : F->atrunc;
    X.a_stop_hard  = ((ulong)i + 1 == m) ? F->a_stop_hard : F->atrunc;
    X.squaring = 1;
    mod_worker_func(&X);
  }
  if (prof) ts[1] = tm_ticks();
  tm_arrive_wait(t, i, e + 1, (int)m);
  if (prof) ts[2] = tm_ticks();
  if ((ulong)i < nf) {
    hp_fft_worker_struct W[MPN_CTX_NCRTS + 1]; int k = 0;
    for (ulong l = i; l < np; l += nf, k++) {
      hp_fft_worker_struct *X = W + k;
      X->fctx = R->ffts + l; X->depth = F->depth; X->ztrunc = F->ztrunc; X->atrunc = F->atrunc;
      X->abuf = abuf + l*stride; X->bbuf = F->M->bbuf + l*stride; X->next = NULL;
      if (k) W[k - 1].next = X;
    }
    hp_fft_worker_func(W);
  }
  if (prof) ts[3] = tm_ticks();
  tm_arrive_wait(t, i, e + 2, (int)nf);
  if (prof) ts[4] = tm_ticks();
  {
    crt_worker_struct *X = &t->cw[i].w;
    X->from_ffts = ll_team_crt ? tm_crt_tab[np - 4] : tm_from_tab[np - 4]; X->z = F->z; X->zn = F->zn; X->zlen = F->zlen; X->fctxs = R->ffts;
    X->abuf = abuf; X->stride = stride; X->crts = R->crts; X->bits = F->bits;
    if (ll_team_crt) { X->start_easy = F->cb[i]; X->stop_easy = F->cb[i + 1]; }
    else {
    X->start_easy = n_round_up((i+0)*F->end_easy/m, BLK_SZ);
    X->stop_easy  = n_round_up((i+1)*F->end_easy/m, BLK_SZ);
    }
    X->overhang = ((ulong)i + 1 == m) ? NULL : X->overhang_buffer;
    crt_worker_func(X);
  }
  if (prof) ts[5] = tm_ticks();
  if (i) atomic_store_explicit(&t->arr[i].e, e + 3, memory_order_release);   /* no reads of F after this */
}
static void hp_team_flat(ulong *z, const ulong *a, ulong an, const hp_precomp_t *M, ll_team_t *t, double *abuf, mpn_ctx_struct *R, uint64_t tin,
                         fuse_job_t *fj, int fm)
{
    tm_flat_t *F = &t->F;
    ulong bits = M->bits, np = M->np, bn = M->bn, m = (ulong)t->n;
    ulong zn = an + bn, alen = n_cdiv(64*an, bits), blen = n_cdiv(64*bn, bits), zlen = alen + blen - 1;
    ulong atrunc = n_round_up(alen, BLK_SZ), ztrunc = n_round_up(zlen, BLK_SZ);
    ulong rounding = (bits%8 == 0) ? 4 : (bits%4 == 0) ? 8 : 16;
    ulong a_stop_easy = n_min(atrunc, (64*an - 33)/bits) & -rounding, a_stop_hard = n_min(atrunc, (64*an + bits - 1)/bits);
    ulong ncrt = R->crts[np-1].coeff_len;
    ulong end_easy = ((zn >= ncrt+1 ? zn - (ncrt+1) : UWORD(0))*64/bits) & -BLK_SZ;
    t->epoch += 4;
    F->a = a; F->z = z; F->M = M; F->R = R; F->abuf = abuf; F->an = an; F->nthreads = m; F->nf = n_min(m, np);
    F->bits = bits; F->np = np; F->depth = M->depth; F->stride = M->stride; F->zn = zn; F->zlen = zlen;
    F->atrunc = atrunc; F->ztrunc = ztrunc; F->a_stop_easy = a_stop_easy; F->a_stop_hard = a_stop_hard; F->rounding = rounding;
    F->end_easy = end_easy; F->e = t->epoch; F->fj = fj; F->fm = fm;
    if (ll_team_crt) tm_crt_bounds(F->cb, m, zlen, zn, ncrt, bits);
    int prof = ll_team_prof; uint64_t tp = prof ? tm_ticks() : 0;
    for (int i = 1; i < t->n; i++) { t->job[i].fn = tm_flat_fn; t->job[i].arg = &t->fa[i]; }
    atomic_fetch_add_explicit(&t->gen, 1, memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);
    int sl = atomic_load_explicit(&t->sleeping, memory_order_seq_cst);
    if (sl) syscall(SYS_futex, &t->gen, FUTEX_WAKE_PRIVATE, 64, NULL, NULL, 0);
    tm_flat_fn(&t->fa[0]);
    unsigned e3 = t->epoch + 3;
    for (int j = 1; j < t->n; j++) while ((int)(atomic_load_explicit(&t->arr[j].e, memory_order_acquire) - e3) < 0) tm_relax();
    uint64_t tb = prof ? tm_ticks() : 0;
    crt_worker_struct *w0 = &t->cw[0].w;
    unsigned char cf = 0;
    slong nhandles = (slong)m - 1;
    for (slong i = 1; i <= nhandles; i++)
    {
        crt_worker_struct *wi = &t->cw[i].w, *wp = &t->cw[i - 1].w;
        ulong start = wi->start_easy*bits/64;
        if (i == nhandles)
            cf = flint_mpn_add_inplace_c(z + start, zn - start, wp->overhang_buffer, ncrt, cf);
        else
        {
            ulong stop = wi->stop_easy*bits/64;
            if (stop > start)
                cf = flint_mpn_add_inplace_c(z + start, stop - start, wp->overhang_buffer, ncrt, cf);
            else
                for (ulong k = 0; k < ncrt; k++) wi->overhang_buffer[k] = wp->overhang_buffer[k];
        }
    }
    (void)w0;
    if (prof) {      /* the same figures as the hub's: per phase, references = the post, then the last arrival of the phase before */
        uint64_t te = tm_ticks(), d = te - tin; ll_team_stats_t *S = &t->S; int n = t->n;
        uint64_t ref[3], arrmax[3] = {0, 0, 0};
        for (int j = 0; j < n; j++) { if (t->ts[j].t[1] > arrmax[0]) arrmax[0] = t->ts[j].t[1]; if ((ulong)j < F->nf && t->ts[j].t[3] > arrmax[1]) arrmax[1] = t->ts[j].t[3]; if (t->ts[j].t[5] > arrmax[2]) arrmax[2] = t->ts[j].t[5]; }
        ref[0] = tp; ref[1] = arrmax[0]; ref[2] = arrmax[1];
        uint64_t lwait[3] = {t->ts[0].t[2] - t->ts[0].t[1], t->ts[0].t[4] - t->ts[0].t[3], tb - t->ts[0].t[5]};
        for (int p = 0; p < 3; p++) {
          uint64_t lmax = 0, lsum = 0, wmax = 0, emax = 0; int last = 0, cnt = 0;
          for (int j = 0; j < n; j++) {
            if (p == 1 && (ulong)j >= F->nf) continue;
            uint64_t st = t->ts[j].t[2*p], en = t->ts[j].t[2*p + 1];
            uint64_t l = st > ref[p] ? st - ref[p] : 0, w = en - st, e = en > ref[p] ? en - ref[p] : 0;
            if (j == 0 || e > emax) { emax = e; last = j; }
            if (j == 0) continue;
            lsum += l; cnt++; if (l > lmax) lmax = l; if (w > wmax) wmax = w;
          }
          S->set[p] += p ? 0 : tp - tin; S->lead[p] += t->ts[0].t[2*p + 1] - t->ts[0].t[2*p]; S->wait[p] += lwait[p];
          S->hlat[p] += lmax; S->hlat_avg[p] += cnt ? lsum / cnt : 0; S->hwork[p] += wmax; S->hend[p] += emax; S->last[last]++;
        }
        S->sleepers[0] += sl != 0; S->ovh += te - tb; S->tot += d; S->n++; if (d > S->max) S->max = d;
        S->nflat++; S->nrange += ll_team_crt != 0;
        int b = d < 2 ? (int)d : 2 * (63 - __builtin_clzll(d)) + (int)((d >> (62 - __builtin_clzll(d))) & 1);
        S->hist[b < 63 ? b : 63]++;
    }
}

static void team_mul(ulong *z, const ulong *a, ulong an, const hp_precomp_t *M, ll_team_t *team, int nth, fuse_t *Fu)
{
    uint64_t tin = ll_team_prof ? tm_ticks() : 0, tm = tin;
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
    fuse_job_t FJ[LL_TEAM_MAX];
    if (Fu)
    {   /* fused (SUMS): thread i converts the coefficients of its own limb chunk */
        ulong a_stop_easy = n_min(atrunc, (64*an - 33)/bits), a_stop_hard = n_min(atrunc, (64*an + bits - 1)/bits);
        ulong rounding = (bits%8 == 0) ? 4 : (bits%4 == 0) ? 8 : 16;
        a_stop_easy &= -rounding;
        mod_worker_struct X0; memset(&X0, 0, sizeof X0);
        X0.to_ffts = (to_ffts_func) M->to_ffts; X0.ffts = R->ffts; X0.stride = stride;
        X0.two_pow_tab = R->vec_two_pow_tab[n_cdiv(np, VEC_SZ) - 1];
        X0.abuf = abuf; X0.a = a; X0.an = an; X0.atrunc = atrunc; X0.squaring = 1;
        for (int i = 0; i < Fu->m; i++)
        {
            FJ[i].X = X0; FJ[i].F = Fu; FJ[i].i = i; FJ[i].bits = bits; FJ[i].np = np; FJ[i].ffts = R->ffts;
            int top = i + 1 == Fu->m;
            FJ[i].X.a_start_easy = Fu->lc[i]*64/bits;
            FJ[i].X.a_stop_easy  = top ? a_stop_easy : Fu->lc[i + 1]*64/bits;
            FJ[i].X.a_start_hard = top ? a_stop_easy : atrunc;
            FJ[i].X.a_stop_hard  = top ? a_stop_hard : atrunc;
        }
    }
    if (team && (team->flat >= 0 ? team->flat : ll_team_flat) && nthreads > 1 && nthreads == (ulong)team->n) { hp_team_flat(z, a, an, M, team, abuf, R, tin, Fu ? FJ : NULL, Fu ? Fu->m : 0); return; }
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
        if (!Fu) tm_run(team, mod_worker_func, wm, sizeof wm[0], (int)nthreads, 0, &tm);
        else tm_run(team, fuse_fn, FJ, sizeof FJ[0], Fu->m, 0, &tm);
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
        tm_run(team, hp_fft_worker_func, wf, sizeof wf[0], (int)nf, 1, &tm);
    }
    /* CRT back, by coefficient range, then the overhang carries */
    {
        ulong n = R->crts[np-1].coeff_len;
        ulong end_easy = (zn >= n+1 ? zn - (n+1) : UWORD(0))*64/bits;
        end_easy &= -BLK_SZ;
        ulong cb[LL_TEAM_MAX + 1];
        if (ll_team_crt) tm_crt_bounds(cb, nthreads, zlen, zn, n, bits);
        for (ulong l = 0; l < nthreads; l++)
        {
            crt_worker_struct* X = w + l;
            X->from_ffts = ll_team_crt ? tm_crt_tab[np - 4] : tm_from_tab[np - 4]; X->z = z; X->zn = zn; X->zlen = zlen; X->fctxs = R->ffts;
            X->abuf = abuf; X->stride = stride; X->crts = R->crts; X->bits = bits;
            if (ll_team_crt) { X->start_easy = cb[l]; X->stop_easy = cb[l + 1]; }
            else {
            X->start_easy = n_round_up((l+0)*end_easy/nthreads, BLK_SZ);
            X->stop_easy  = n_round_up((l+1)*end_easy/nthreads, BLK_SZ);
            }
            X->overhang = (l + 1 == nthreads) ? NULL : X->overhang_buffer;
        }
        tm_run(team, crt_worker_func, w, sizeof w[0], (int)nthreads, 2, &tm);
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
    if (ll_team_prof && team && nthreads > 1) {
        uint64_t te = tm_ticks(), d = te - tin; team->S.ovh += te - tm; team->S.tot += d; team->S.n++; team->S.nrange += ll_team_crt != 0;
        if (d > team->S.max) team->S.max = d;
        int b = d < 2 ? (int)d : 2 * (63 - __builtin_clzll(d)) + (int)((d >> (62 - __builtin_clzll(d))) & 1);
        team->S.hist[b < 63 ? b : 63]++;
    }
}

void hp_mul_precomp_team(ulong *z, const ulong *a, ulong an, const hp_precomp_t *M, ll_team_t *team, int nth)
{
    team_mul(z, a, an, M, team, nth, NULL);
}
// z = (sum of the slices sp[k][0..sl[k]), sl[k] <= L) * b, the range sum fused into the residue pass. Q (L + 1 limbs)
// receives q in a redundant form: q = Q + sum of co[i] 2^(64 lc[i+1]); *nco carries, returned for residue checks.
// Returns 0 (and does nothing) if it does not apply: q too long for the precomp, or not enough headroom.
int hp_mul_precomp_team_sum(ulong *z, const ulong *const *sp, const size_t *sl, int ns, size_t L, ulong *Q,
                            const hp_precomp_t *M, ll_team_t *team, ulong *co, size_t *lc, int *nco)
{
    mpn_ctx_struct *R = hp_ctx();
    ulong an = L + 1, bits = M->bits;
    if (an > M->an_max) return 0;
    ulong bound = 0;
    for (ulong i = 0; i < R->profiles_size; i++) if (R->profiles[i].np == M->np && R->profiles[i].bits == bits) bound = R->profiles[i].bn_bound;
    ulong mn = an < M->bn ? an : M->bn;
    if (bound < mn + 64*LL_TEAM_MAX*64) return 0;       /* the carries add < 64 per chunk to a few coefficients */
    ulong rounding = (bits%8 == 0) ? 4 : (bits%4 == 0) ? 8 : 16;
    ulong g;                                            /* chunk unit in limbs: lcm(64, bits rounding) / 64 */
    { ulong br = bits*rounding, x = 64, y = br; while (y) { ulong t = x % y; x = y; y = t; } g = br / x; }
    ulong alen = n_cdiv(64*an, bits), atrunc = n_round_up(alen, BLK_SZ);
    ulong a_stop_easy = n_min(atrunc, (64*an - 33)/bits) & -rounding;
    size_t lmax = a_stop_easy*bits/64;                  /* non-top chunks end at or below the easy part's end */
    int n = ll_team_size(team);
    fuse_t F; F.sp = sp; F.sl = sl; F.ns = ns; F.Q = Q; F.L = L;
    size_t ch = n_round_up(n_cdiv(L, n), g);
    int m = 0; F.lc[0] = 0;
    for (int i = 0; i < n; i++)
    {
        size_t c1 = F.lc[i] + ch;
        if (i + 1 == n || c1 >= lmax || c1 >= L) { m = i + 1; F.lc[m] = an; break; }
        F.lc[i + 1] = c1; 
    }
    F.m = m;
    team_mul(z, Q, an, M, team, n, &F);
    *nco = m;
    for (int i = 0; i < m; i++) { co[i] = F.co[i]; lc[i + 1] = F.lc[i + 1]; }
    lc[0] = 0;
    return 1;
}

// SUMS lane: Q[0..L] = the sum of the slices sp[k][0..sl[k]) (each sl[k] <= L), split over the team by limb chunks;
// each thread sums its chunk of every slice, then the caller passes the chunks' carries up (usually one limb each).
// Returns the normalized length. Q needs L + 1 limbs.
typedef struct { ulong *Q; const ulong *const *sp; const size_t *sl; int ns; size_t c0, c1; ulong co; char pad[64]; } tsum_job_t;
static void tsum_fn(void *v)
{
    tsum_job_t *j = v; size_t c0 = j->c0, c1 = j->c1, w = c1 - c0; ulong co = 0; int first = 1;
    if (!w) { j->co = 0; return; }
    for (int k = 0; k < j->ns; k++)
    {
        size_t e = j->sl[k] < c1 ? j->sl[k] : c1;
        if (e <= c0) continue;
        if (first) { memcpy(j->Q + c0, j->sp[k] + c0, (e - c0) * sizeof(ulong)); if (e < c1) memset(j->Q + e, 0, (c1 - e) * sizeof(ulong)); first = 0; }
        else co += mpn_add(j->Q + c0, j->Q + c0, w, j->sp[k] + c0, e - c0);
    }
    if (first) memset(j->Q + c0, 0, w * sizeof(ulong));
    j->co = co;
}
size_t hp_team_sum(ll_team_t *team, ulong *Q, const ulong *const *sp, const size_t *sl, int ns, size_t L)
{
    int n = ll_team_size(team);
    tsum_job_t J[LL_TEAM_MAX];
    size_t ch = (L + n - 1) / n; ch = (ch + 7) & ~(size_t)7;          /* chunks of whole cache lines */
    int m = 0;
    for (int i = 0; i < n; i++)
    {
        size_t c0 = (size_t)i * ch, c1 = c0 + ch;
        if (c0 > L) c0 = L; if (c1 > L) c1 = L;
        J[i] = (tsum_job_t){Q, sp, sl, ns, c0, c1, 0, {0}};
        if (c1 > c0) m = i + 1;
    }
    { uint64_t tm0 = 0; tm_run(team, tsum_fn, J, sizeof J[0], m, -1, &tm0); }
    ulong cy = 0;
    for (int i = 0; i < m; i++)
    {
        if (cy) cy = mpn_add_1(Q + J[i].c0, Q + J[i].c0, J[i].c1 - J[i].c0, cy);
        cy += J[i].co;
    }
    Q[L] = cy;
    size_t qn = L + 1; while (qn && !Q[qn - 1]) qn--;
    return qn;
}
