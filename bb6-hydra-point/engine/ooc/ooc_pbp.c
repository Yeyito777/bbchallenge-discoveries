/* ooc_pbp.c: 4-step Bailey 1-prime-in-RAM out-of-core cached-transform multiply (included by ooc/ooc.c).
 *
 * Cuts disk writes from 5.56 B/B down to 1.00 B/B (-82%, online-CRT mode when Z fits in budget)
 * or 3.28 B/B (-41%, streaming C_l mode when Z stays on disk), with 100% 4096-aligned sequential O_DIRECT I/O.
 * Uses a 4-step Bailey matrix split (l1, l2 <= 18) so FLINT's w2tab stays <= 8 MB total across all 8 primes
 * (vs >1 TB for flat depth-35 FFT!), buffers only Rout * C doubles, and fuses Row-FFT + Stream-Bhat +
 * Pointwise-Mul + Row-IFFT into a single L2-resident pass.
 *
 * Activated via env:
 *   OOC_PBP=1  auto: builds PBP bhat when 1-prime buffer fits in budget (OOC_PBP_GB or cfg->ram),
 *              uses Online-CRT (1.00 B/B) when ram_online fits in budget, else Streaming C_l (3.28 B/B).
 *   OOC_PBP=2  force Online-CRT (when headroom guard holds, else exact Streaming C_l)
 *   OOC_PBP=3  force Streaming C_l
 *   OOC_PBP_GB=<float>  per-product RAM budget in GB (overrides cfg->ram when set)
 *   OOC_GPU=1  (builds with USE_CUDA) 3-prime 64-bit NTT store and products on the GPU where the shape fits (below)
 * Bit-exact and supports -DSUM (cfg->nadd > 0) and -Q residues. */
#include "../fftp/hp_pbp.c"

static _Atomic unsigned long OPBP_NBHAT, OPBP_NONLINE, OPBP_NSTREAM;
static _Atomic size_t OPBP_IOBYTES;
static pthread_mutex_t OPBP_STAT_M = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t OPBP_RUN_M = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t OPBP_RUN_CV = PTHREAD_COND_INITIALIZER;
static size_t OPBP_RUN_HELD;
static double OPBP_TIME;

/* RAM held by concurrent OOC_PBP products, which the -XB budget does not see.
 * OOC_PBP_TOTAL_GB=<float>: products run together while their buffers sum to at most this; one product always runs.
 * Unset or 0: one product at a time. */
static size_t opbp_total(void)
{
    static double gb = -1.0;
    if (gb < 0.0) { const char *e = getenv("OOC_PBP_TOTAL_GB"); gb = e ? atof(e) : 0.0; if (gb < 0.0) gb = 0.0; }
    return (size_t)(gb * 1e9);
}
static void opbp_run_take(size_t need)
{
    size_t tot = opbp_total();
    pthread_mutex_lock(&OPBP_RUN_M);
    while (OPBP_RUN_HELD > 0 && (tot == 0 || OPBP_RUN_HELD + need > tot)) pthread_cond_wait(&OPBP_RUN_CV, &OPBP_RUN_M);
    OPBP_RUN_HELD += need ? need : 1;
    pthread_mutex_unlock(&OPBP_RUN_M);
}
static void opbp_run_give(size_t need)
{
    pthread_mutex_lock(&OPBP_RUN_M);
    OPBP_RUN_HELD -= need ? need : 1;
    pthread_cond_broadcast(&OPBP_RUN_CV);
    pthread_mutex_unlock(&OPBP_RUN_M);
}

static int opbp_threads(const ooc_cfg_t *cfg)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("OOC_PBP_TH"); v = e ? atoi(e) : 0; }
    if (v > 0) return v;
    return (cfg && cfg->threads) ? cfg->threads : omp_get_max_threads();
}

void ooc_pbp_stats(unsigned long *nbhat, unsigned long *nonline, unsigned long *nstream, double *t_pbp, size_t *io_pbp)
{
    if (nbhat) *nbhat = atomic_load(&OPBP_NBHAT);
    if (nonline) *nonline = atomic_load(&OPBP_NONLINE);
    if (nstream) *nstream = atomic_load(&OPBP_NSTREAM);
    if (io_pbp) *io_pbp = atomic_load(&OPBP_IOBYTES);
    if (t_pbp) { pthread_mutex_lock(&OPBP_STAT_M); *t_pbp = OPBP_TIME; pthread_mutex_unlock(&OPBP_STAT_M); }
}

static void *opbp_alloc(size_t bytes, int *mapped, size_t *mapb)
{
    if (bytes >= ((size_t)64 << 20)) {
        size_t sz = n_round_up(bytes, (size_t)2 << 20);
        void *p = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) { madvise(p, sz, MADV_HUGEPAGE); *mapped = 1; *mapb = sz; return p; }
    }
    *mapped = 0; *mapb = 0;
    return flint_aligned_alloc(4096, n_round_up(bytes ? bytes : 1, 4096));
}
static void opbp_free(void *p, int mapped, size_t mapb)
{
    if (!p) return;
    if (mapped) munmap(p, mapb); else flint_aligned_free(p);
}

static int opbp_env(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("OOC_PBP"); v = e ? atoi(e) : 0; }
    return v;
}

static size_t opbp_budget(const ooc_cfg_t *cfg)
{
    static double gb = -2.0;
    if (gb < -1.0) { const char *e = getenv("OOC_PBP_GB"); gb = e ? atof(e) : -0.5; }
    if (gb >= 0.0) return (size_t)(gb * 1e9);
    return cfg ? cfg->ram : 0;
}

/* Exact 1% bn_bound safety headroom check so online-CRT qsum rounding is mathematically exact for ALL inputs. */
static int opbp_online_headroom_ok(const plan_t *P, ulong kf)
{
    if (P->np < 4 || P->np > 8) return 0;
    const mpn_ctx_struct *R = P->ctx;
    ulong mn = n_min(P->an, P->bn);
    if (kf > 1 && mn > ULONG_MAX / kf) return 0;
    ulong eff = mn * kf;
    for (ulong i = 0; i < R->profiles_size; i++) {
        if (R->profiles[i].np == P->np && R->profiles[i].bits == P->bits) {
            ulong safe_bnd = (R->profiles[i].bn_bound / 100) * 99;
            return eff <= safe_bnd;
        }
    }
    return 0;
}

/* Stream an ooc_obj_t X (xn limbs, plus optional nax addends) into single-prime double buffer buf[0..xtrunc).
 * If rc != NULL, accumulates the residue of X (+ addends) mod rc->p into *racc. */
static void opbp_load_to_prime(double *buf, ulong xtrunc, ulong bits, const sd_fft_ctx_struct *Q,
                               const double *two_pow, ooc_obj_t *X, ulong xn,
                               ooc_obj_t *const *ax, const unsigned long *axn, int nax,
                               int nth, const resid_t *rc, uint64_t *racc)
{
    const ulong CH_C = 16384; /* 16384 coeffs per chunk: multiple of BLK_SZ=256 and 8192B-aligned limbs */
    const ulong CH_L = (CH_C * bits) / 64;
    ulong nch = n_cdiv(xtrunc, CH_C);
    uint64_t total_res = 0;

    #pragma omp parallel num_threads(nth)
    {
        ulong *ab = al4k((CH_L + 8) * sizeof(ulong));
        double *dt = nax ? al4k(CH_C * sizeof(double)) : NULL;
        rcache_t rk = {0};
        uint64_t myres = 0;

        #pragma omp for schedule(dynamic, 1)
        for (ulong ch = 0; ch < nch; ch++) {
            ulong c0 = ch * CH_C;
            ulong c1 = n_min(c0 + CH_C, xtrunc);
            ulong nc = c1 - c0;
            ulong w0 = (c0 * bits) / 64;
            ulong wlen = (nc * bits) / 64;
            double *dst = buf + c0;

            if (w0 < xn) {
                ulong have = n_min(wlen + 4, xn - w0);
                ooc_obj_rw(X, w0 * 8, ab, have * 8, 0);
                if (have < wlen + 4) memset(ab + have, 0, (wlen + 4 - have) * 8);
                if (rc) {
                    ulong rlen = n_min(wlen, xn - w0);
                    uint64_t pw = r_powmod(rc->R[1], w0, rc->p);
                    myres = r_addmod(myres, r_mulmod(resid_c(rc, ab, rlen, &rk), pw, rc->p), rc->p);
                }
                slow_mpn_to_fft(Q, dst, nc, ab, wlen + 4, bits, two_pow);
            } else {
                memset(dst, 0, nc * sizeof(double));
            }

            for (int a = 0; a < nax; a++) {
                if (w0 < axn[a]) {
                    ulong have = n_min(wlen + 4, axn[a] - w0);
                    ooc_obj_rw(ax[a], w0 * 8, ab, have * 8, 0);
                    if (have < wlen + 4) memset(ab + have, 0, (wlen + 4 - have) * 8);
                    if (rc) {
                        ulong rlen = n_min(wlen, axn[a] - w0);
                        uint64_t pw = r_powmod(rc->R[1], w0, rc->p);
                        myres = r_addmod(myres, r_mulmod(resid_c(rc, ab, rlen, &rk), pw, rc->p), rc->p);
                    }
                    slow_mpn_to_fft(Q, dt, nc, ab, wlen + 4, bits, two_pow);
                    double pl = Q->p;
                    for (ulong i = 0; i < nc; i++)
                        dst[i] = vec1d_reduce_pm1n_to_pmhn(dst[i] + dt[i], pl);
                }
            }
        }
        if (rc) { _Pragma("omp critical") total_res = r_addmod(total_res, myres, rc->p); }
        flint_aligned_free(ab);
        if (dt) flint_aligned_free(dt);
    }
    if (rc && racc) *racc = total_res;
}

/* 4-step Bailey column forward pass on buf[0..Rout*C):
 * Input is in buf[0..Rx*C) (row r, col m at buf[r*C + m]); output is in buf[0..Rout*C) twisted by zeta_s^m. */
static void opbp_col_fft_omp(sd_fft_ctx_struct *Q, double *buf, ulong l1, ulong l2, ulong Rx, ulong Rout, int nth)
{
    ulong R = n_pow2(l1), C = n_pow2(l2), Lt = l1 + l2;
    ulong w = nmod_pow_ui(Q->primitive_root, (Q->mod.n - 1) >> Lt, Q->mod);
    double *zeta = flint_aligned_alloc(64, Rout * sizeof(double));
    ulong *zeta_u = flint_aligned_alloc(64, Rout * sizeof(ulong));
    for (ulong s = 0; s < Rout; s++) {
        ulong e = brev(tidx(l1, s), l1);
        ulong zu = nmod_pow_ui(w, e, Q->mod);
        zeta_u[s] = zu;
        zeta[s] = tod(zu, Q->p);
    }
    const ulong MC = 64; /* 64 columns per dynamic chunk: amortizes twist_start over 8x 8-col blocks */
    ulong nblk = C / MC;

    #pragma omp parallel num_threads(nth)
    {
        double *col = al4k(8 * R * sizeof(double));
        double *cur = flint_aligned_alloc(64, Rout * sizeof(double));
        vec8d nv = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);

        #pragma omp for schedule(dynamic, 1)
        for (ulong bi = 0; bi < nblk; bi++) {
            ulong m0 = bi * MC;
            for (ulong s = 0; s < Rout; s++)
                cur[s] = tod(nmod_pow_ui(zeta_u[s], m0, Q->mod), Q->p);

            for (ulong off = 0; off < MC; off += 8) {
                ulong mc = m0 + off;
                for (ulong r = 0; r < Rx; r += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = buf + (r + k) * C + mc; out[k] = col + k * R + r; }
                    tr8(out, in);
                }
                for (int k = 0; k < 8; k++)
                    sd_fft_trunc(Q, col + k * R, l1, Rx, Rout);
                for (int k = 0; k < 8; k++) {
                    double *x = col + k * R;
                    for (ulong s = 0; s < Rout; s += 8) {
                        vec8d cv = vec8d_load(cur + s);
                        vec8d_store(x + s, vec8d_mulmod(vec8d_load(x + s), cv, nv, ninv));
                        vec8d_store(cur + s, vec8d_mulmod(cv, vec8d_load(zeta + s), nv, ninv));
                    }
                }
                for (ulong s = 0; s < Rout; s += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = col + k * R + s; out[k] = buf + (s + k) * C + mc; }
                    tr8(out, in);
                }
            }
        }
        flint_aligned_free(cur);
        flint_aligned_free(col);
    }
    flint_aligned_free(zeta_u);
    flint_aligned_free(zeta);
}

/* 4-step Bailey column inverse pass on buf[0..Rout*C): untwist by zetainv_s^m, inverse length-R FFT -> linear order. */
static void opbp_col_ifft_omp(sd_fft_ctx_struct *Q, double *buf, ulong l1, ulong l2, ulong Rout, int nth)
{
    ulong R = n_pow2(l1), C = n_pow2(l2), Lt = l1 + l2;
    ulong w = nmod_pow_ui(Q->primitive_root, (Q->mod.n - 1) >> Lt, Q->mod);
    ulong winv = nmod_inv(w, Q->mod);
    double *zinv = flint_aligned_alloc(64, Rout * sizeof(double));
    ulong *zinv_u = flint_aligned_alloc(64, Rout * sizeof(ulong));
    for (ulong s = 0; s < Rout; s++) {
        ulong e = brev(tidx(l1, s), l1);
        ulong zu = nmod_pow_ui(winv, e, Q->mod);
        zinv_u[s] = zu;
        zinv[s] = tod(zu, Q->p);
    }
    const ulong MC = 64;
    ulong nblk = C / MC;

    #pragma omp parallel num_threads(nth)
    {
        double *col = al4k(8 * R * sizeof(double));
        double *cur = flint_aligned_alloc(64, Rout * sizeof(double));
        vec8d nv = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);

        #pragma omp for schedule(dynamic, 1)
        for (ulong bi = 0; bi < nblk; bi++) {
            ulong m0 = bi * MC;
            for (ulong s = 0; s < Rout; s++)
                cur[s] = tod(nmod_pow_ui(zinv_u[s], m0, Q->mod), Q->p);

            for (ulong off = 0; off < MC; off += 8) {
                ulong mc = m0 + off;
                for (ulong s = 0; s < Rout; s += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = buf + (s + k) * C + mc; out[k] = col + k * R + s; }
                    tr8(out, in);
                }
                for (int k = 0; k < 8; k++) {
                    double *x = col + k * R;
                    for (ulong s = 0; s < Rout; s += 8) {
                        vec8d cv = vec8d_load(cur + s);
                        vec8d_store(x + s, vec8d_mulmod(vec8d_load(x + s), cv, nv, ninv));
                        vec8d_store(cur + s, vec8d_mulmod(cv, vec8d_load(zinv + s), nv, ninv));
                    }
                }
                for (int k = 0; k < 8; k++)
                    sd_ifft_trunc(Q, col + k * R, l1, Rout);
                for (ulong r = 0; r < Rout; r += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = col + k * R + r; out[k] = buf + (r + k) * C + mc; }
                    tr8(out, in);
                }
            }
        }
        flint_aligned_free(cur);
        flint_aligned_free(col);
    }
    flint_aligned_free(zinv_u);
    flint_aligned_free(zinv);
}

/* Pack50 buf[0..ztrunc) and write sequentially to dst at byte offset base_off (100% 4096-aligned for O_DIRECT). */
static void opbp_write_packed(ooc_obj_t *dst, size_t base_off, const double *buf, ulong ztrunc,
                              const sd_fft_ctx_struct *Q, int nth)
{
    const ulong CH = 524288; /* 524288 doubles -> 3,276,800 B = 800 * 4096 B */
    ulong nch = n_cdiv(ztrunc, CH);
    #pragma omp parallel num_threads(nth)
    {
        uint64_t *pk = al4k((CH / 32) * 25 * 8 + 4096);
        #pragma omp for schedule(dynamic, 1)
        for (ulong ch = 0; ch < nch; ch++) {
            ulong i0 = ch * CH, n = n_min(CH, ztrunc - i0);
            pack50(pk, buf + i0, n, Q);
            size_t off = base_off + (size_t)(i0 / 32) * 25 * 8;
            size_t len = (size_t)(n / 32) * 25 * 8;
            size_t len4k = n_round_up(len, 4096);
            if (len4k > len) memset((unsigned char *)pk + len, 0, len4k - len);
            ooc_obj_rw(dst, off, pk, len4k, 1);
        }
        flint_aligned_free(pk);
    }
}

/* Online-CRT OpenMP prime accumulation and final subtraction (for Online-CRT mode when Z fits in RAM) */
static void opbp_acc_omp(ulong *z, ulong *ztail, ulong zn, uint32_t *qsum, const double *abuf,
                         ulong zlen, ulong bits, ulong np, const ulong *Ml, const sd_fft_ctx_struct *Q, int nth)
{
    ulong N = hp_ctx()->crts[np - 1].coeff_len;
    ulong end_easy = (zn > N + 2) ? (((zn - N - 2) * 64 / bits) & ~(ulong)15) : 0;
    if (end_easy > zlen) end_easy = zlen & ~(ulong)15;
    ulong nt = (ulong)(nth > 64 ? 64 : (nth < 1 ? 1 : nth));
    if (end_easy < 1024 * nt) nt = end_easy >= 1024 ? end_easy / 1024 : 1;
    if (nt < 1) nt = 1;

    ulong i_b[65], w_b[65];
    i_b[0] = 0; w_b[0] = 0;
    for (ulong t = 1; t < nt; t++) {
        ulong ib = ((t * end_easy) / nt) & ~(ulong)15;
        if (ib < i_b[t - 1]) ib = i_b[t - 1];
        i_b[t] = ib; w_b[t] = (ib * bits) >> 6;
    }
    i_b[nt] = zlen; w_b[nt] = zn;

    pbp_acc_job_t jobs[64];
    void (*acc_fn)(void *) = pbp_acc_tab[np - 4];
    #pragma omp parallel for num_threads((int)nt) schedule(static, 1)
    for (ulong t = 0; t < nt; t++) {
        jobs[t].z = z; jobs[t].w0 = w_b[t]; jobs[t].w1 = w_b[t + 1];
        jobs[t].qsum = qsum; jobs[t].abuf = abuf;
        jobs[t].i0 = i_b[t]; jobs[t].i1 = i_b[t + 1];
        jobs[t].bits = bits; jobs[t].Ml = Ml; jobs[t].Q = Q;
        acc_fn(&jobs[t]);
    }
    for (ulong t = 0; t < nt; t++) {
        ulong w = w_b[t + 1]; unsigned char cf = 0;
        for (ulong k = 0; k < PBP_OVH; k++) {
            if (w + k < zn) cf = _addcarry_ulong(cf, z[w + k], jobs[t].ovh[k], &z[w + k]);
            else { ulong ti = (w + k) - zn; if (ti < PBP_OVH) cf = _addcarry_ulong(cf, ztail[ti], jobs[t].ovh[k], &ztail[ti]); }
        }
        for (ulong kw = w + PBP_OVH; cf; kw++) {
            if (kw < zn) cf = (++z[kw] == 0);
            else { ulong ti = kw - zn; if (ti < PBP_OVH) cf = (++ztail[ti] == 0); else break; }
        }
    }
}

static void opbp_sub_omp(ulong *z, ulong *ztail, ulong zn, const uint32_t *qsum,
                         ulong zlen, ulong bits, ulong np, const ulong *Mprod, int nth)
{
    ulong N = hp_ctx()->crts[np - 1].coeff_len;
    ulong end_easy = (zn > N + 2) ? (((zn - N - 2) * 64 / bits) & ~(ulong)15) : 0;
    if (end_easy > zlen) end_easy = zlen & ~(ulong)15;
    ulong nt = (ulong)(nth > 64 ? 64 : (nth < 1 ? 1 : nth));
    if (end_easy < 1024 * nt) nt = end_easy >= 1024 ? end_easy / 1024 : 1;
    if (nt < 1) nt = 1;

    ulong i_b[65], w_b[65];
    i_b[0] = 0; w_b[0] = 0;
    for (ulong t = 1; t < nt; t++) {
        ulong ib = ((t * end_easy) / nt) & ~(ulong)15;
        if (ib < i_b[t - 1]) ib = i_b[t - 1];
        i_b[t] = ib; w_b[t] = (ib * bits) >> 6;
    }
    i_b[nt] = zlen; w_b[nt] = zn;

    pbp_sub_job_t jobs[64];
    void (*sub_fn)(void *) = pbp_sub_tab[np - 4];
    #pragma omp parallel for num_threads((int)nt) schedule(static, 1)
    for (ulong t = 0; t < nt; t++) {
        jobs[t].z = z; jobs[t].w0 = w_b[t]; jobs[t].w1 = w_b[t + 1];
        jobs[t].qsum = qsum; jobs[t].i0 = i_b[t]; jobs[t].i1 = i_b[t + 1];
        jobs[t].bits = bits; jobs[t].Mprod = Mprod;
        sub_fn(&jobs[t]);
    }
    for (ulong t = 0; t < nt; t++) {
        ulong w = w_b[t + 1]; unsigned char bw = 0;
        for (ulong k = 0; k < PBP_OVH; k++) {
            if (w + k < zn) bw = _subborrow_ulong(bw, z[w + k], jobs[t].ovh[k], &z[w + k]);
            else { ulong ti = (w + k) - zn; if (ti < PBP_OVH) bw = _subborrow_ulong(bw, ztail[ti], jobs[t].ovh[k], &ztail[ti]); }
        }
        for (ulong kw = w + PBP_OVH; bw; kw++) {
            if (kw < zn) { ulong old = z[kw]; z[kw] = old - 1; bw = (old == 0); }
            else { ulong ti = kw - zn; if (ti < PBP_OVH) { ulong old = ztail[ti]; ztail[ti] = old - 1; bw = (old == 0); } else break; }
        }
    }
}

#ifdef USE_CUDA
/* ---------------------------------------------------------------- OOC_GPU=1: 3-prime 64-bit NTT disk products
 * With OOC_PBP >= 1 and env OOC_GPU=1 (builds with USE_CUDA), a cached transform of a power whose shape the GPU's three
 * 64-bit primes allow is built with gpu_bailey_fwd and stored as 3 x Rout*C raw residues (no 50-bit packing: 24 B per
 * point against FLINT's 6-8 primes x 6.25 B), and its products run gpu_bailey_fwd / gpu_bailey_mul_inv per prime
 * and gpu_crt3_carry. One limb per coefficient (exact: min(an, bn) * kf * (2^64-1)^2 < p0 p1 p2), the residue of A
 * (with its -DSUM addends) and of Z computed on the way (-Q), OOC_FAULT hooks as the other paths.
 * A shape that does not fit (2-adicity, CRT bound, OOC_PBP_GB budget for 2 one-prime buffers) keeps FLINT's PBP or
 * the classic multiply; a GPU call that returns 0 is redone by the CPU reference (cuda/gpu_ntt_stub.c's gnref_*),
 * which a start-up self-test checks the library against (OOC_GPU is turned off if they disagree). */
#include "../cuda/gpu_ntt.h"
#define GPU_NTT_REF_ONLY 1
#include "../cuda/gpu_ntt_stub.c"
#undef GPU_NTT_REF_ONLY

static _Atomic unsigned long OGPU_NBHAT, OGPU_NMUL, OGPU_NCPU, OGPU_NONLINE;
static int OGPU_OK; static unsigned OGPU_V2; static uint64_t OGPU_P[3];
static pthread_once_t OGPU_ONCE = PTHREAD_ONCE_INIT;

void ooc_gpu_stats(unsigned long *nbhat, unsigned long *nmul, unsigned long *ncpu, unsigned long *nonline)
{
    if (nbhat) *nbhat = atomic_load(&OGPU_NBHAT);
    if (nmul) *nmul = atomic_load(&OGPU_NMUL);
    if (ncpu) *ncpu = atomic_load(&OGPU_NCPU);
    if (nonline) *nonline = atomic_load(&OGPU_NONLINE);
}

/* the library against the CPU reference on small truncated shapes: transforms, products, CRT */
static int ogpu_selftest(void)
{
    uint64_t s = 0x9e3779b97f4a7c15ull;
    #define OGPU_RND() (s ^= s << 13, s ^= s >> 7, s ^= s << 17, s)
    const size_t l1 = 4, l2 = 3, R = 16, C = 8, Ra = 5, Rb = 6, Rout = 11, Rmax = 13;
    uint64_t a[16 * 8], b[16 * 8], ra[16 * 8], rb[16 * 8];
    for (int pi = 0; pi < 3; pi++) {
        uint64_t p = OGPU_P[pi];
        memset(a, 0, sizeof a); memset(b, 0, sizeof b);
        for (size_t i = 0; i < Ra * C; i++) a[i] = OGPU_RND() % p;
        for (size_t i = 0; i < Rb * C; i++) b[i] = OGPU_RND() % p;
        memcpy(ra, a, sizeof a); memcpy(rb, b, sizeof b);
        if (!gpu_bailey_fwd(a, l1, l2, Ra, Rout, pi) || !gpu_bailey_fwd(b, l1, l2, Rb, Rmax, pi)) return 0;
        if (!gnref_fwd(ra, l1, l2, Ra, Rout, p) || !gnref_fwd(rb, l1, l2, Rb, Rmax, p)) return -1;
        if (memcmp(a, ra, Rout * C * 8) || memcmp(b, rb, Rmax * C * 8)) return -1;
        if (!gpu_bailey_mul_inv(a, b, l1, l2, Rout, pi)) return 0;
        if (!gnref_mul_inv(ra, rb, l1, l2, Rout, p) || memcmp(a, ra, Rout * C * 8)) return -1;
    }
    (void)R;
    uint64_t r[3][40], z[44], zr[44];
    for (int i = 0; i < 40; i++) for (int k = 0; k < 3; k++) r[k][i] = OGPU_RND() % OGPU_P[k];
    if (!gpu_crt3_carry(z, 44, r[0], r[1], r[2], 40)) return 0;
    gnref_crt3_carry(zr, 44, r[0], r[1], r[2], 40, OGPU_P);
    #undef OGPU_RND
    return memcmp(z, zr, sizeof z) ? -1 : 1;
}
static void ogpu_init_once(void)
{
    const char *e = getenv("OOC_GPU");
    if (!e || atoi(e) <= 0) return;
    if (gpu_ntt_init(0) < 0) { fprintf(stderr, "OOC_GPU: no GPU (gpu_ntt_init failed): disk products stay on the CPU\n"); return; }
    if (gpu_ntt_prime_count() != 3) { fprintf(stderr, "OOC_GPU: the library has %d primes, not 3: off\n", gpu_ntt_prime_count()); return; }
    unsigned v2 = 64;
    for (int i = 0; i < 3; i++) {
        OGPU_P[i] = gpu_ntt_prime(i);
        if (OGPU_P[i] < (1ull << 63) || !(OGPU_P[i] & 1) || !gnref_root(OGPU_P[i], 1)) { fprintf(stderr, "OOC_GPU: prime %d (%lu) unusable: off\n", i, (unsigned long)OGPU_P[i]); return; }
        unsigned t = (unsigned)__builtin_ctzll(OGPU_P[i] - 1); if (t < v2) v2 = t;
    }
    if (OGPU_P[0] == OGPU_P[1] || OGPU_P[0] == OGPU_P[2] || OGPU_P[1] == OGPU_P[2]) { fprintf(stderr, "OOC_GPU: primes not distinct: off\n"); return; }
    int t = 0;
    for (int k = 0; k < 3 && t == 0; k++) t = ogpu_selftest();     /* a declined call (0) is retried; a mismatch (-1) is final */
    if (t <= 0) { fprintf(stderr, "OOC_GPU: self-test %s: off\n", t < 0 ? "found the library's transforms differ from the reference layout (cuda/gpu_ntt_stub.c)" : "call declined"); return; }
    OGPU_V2 = v2; OGPU_OK = 1;
}
static int ogpu_on(void) { pthread_once(&OGPU_ONCE, ogpu_init_once); return OGPU_OK; }

/* exact CRT bound for one-limb coefficients: mn * kf * (2^64-1)^2 < p0 p1 p2 */
static int ogpu_bound_ok(ulong mn, ulong kf)
{
    mpz_t a, b; mpz_init(a); mpz_init(b);
    mpz_set_ui(a, 1); mpz_mul_2exp(a, a, 64); mpz_sub_ui(a, a, 1); mpz_mul(a, a, a); mpz_mul_ui(a, a, mn); mpz_mul_ui(a, a, kf);
    mpz_set_ui(b, OGPU_P[0]); mpz_mul_ui(b, b, OGPU_P[1]); mpz_mul_ui(b, b, OGPU_P[2]);
    int ok = mpz_cmp(a, b) < 0;
    mpz_clear(a); mpz_clear(b);
    return ok;
}

/* buf[0..nz) = (X + addends) limb by limb mod p (zero from the longest operand on); the residue of the sum mod rc->p
 * into *racc when rc (computed on the raw limbs) */
static void ogpu_load(uint64_t *buf, ulong nz, uint64_t p, ooc_obj_t *X, ulong xn,
                      ooc_obj_t *const *ax, const unsigned long *axn, int nax, int nth, const resid_t *rc, uint64_t *racc)
{
    const ulong CH = 65536;                       /* limbs per chunk: 512 KB, 4096-aligned offsets */
    ulong nch = n_cdiv(nz, CH);
    uint64_t total = 0;
    #pragma omp parallel num_threads(nth)
    {
        uint64_t *t = nax ? al4k(CH * 8) : NULL;
        rcache_t rk = {0}; uint64_t my = 0;
        #pragma omp for schedule(dynamic, 1)
        for (ulong ch = 0; ch < nch; ch++) {
            ulong w0 = ch * CH, nc = n_min(CH, nz - w0);
            uint64_t *d = buf + w0;
            ulong have = w0 < xn ? n_min(nc, xn - w0) : 0;
            if (have) {
                ooc_obj_rw(X, w0 * 8, d, have * 8, 0);
                if (rc) my = r_addmod(my, r_mulmod(resid_c(rc, d, have, &rk), r_powmod(rc->R[1], w0, rc->p), rc->p), rc->p);
                for (ulong i = 0; i < have; i++) if (d[i] >= p) d[i] -= p;
            }
            if (have < nc) memset(d + have, 0, (nc - have) * 8);
            for (int k = 0; k < nax; k++) {
                ulong h = w0 < axn[k] ? n_min(nc, axn[k] - w0) : 0;
                if (!h) continue;
                ooc_obj_rw(ax[k], w0 * 8, t, h * 8, 0);
                if (rc) my = r_addmod(my, r_mulmod(resid_c(rc, t, h, &rk), r_powmod(rc->R[1], w0, rc->p), rc->p), rc->p);
                for (ulong i = 0; i < h; i++) d[i] = gn_add(d[i], t[i] >= p ? t[i] - p : t[i], p);
            }
        }
        if (rc) { _Pragma("omp critical") total = r_addmod(total, my, rc->p); }
        if (t) flint_aligned_free(t);
    }
    if (rc && racc) *racc = total;
}

/* the cached transform of B (bn limbs) for products with A of at most an_max limbs; 0: shape not for the GPU */
static int ogpu_bhat_build(ooc_bhat_t *H, ooc_obj_t *B, ulong bn, ulong an_max, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, int mode)
{
    if (!ogpu_on() || !bn || !an_max) return 0;
    ulong kf = ooc_kf(cfg), zlen_max = an_max + bn - 1;
    if (!ogpu_bound_ok(n_min(an_max, bn), kf)) return 0;
    ulong L = n_max(2, n_clog2(zlen_max));
    if (L > OGPU_V2) return 0;
    ulong l2 = (L + 1) / 2, l1 = L - l2, R = n_pow2(l1), C = n_pow2(l2);
    ulong Rb = n_cdiv(bn, C), Rout_max = n_min(R, n_round_up(n_cdiv(zlen_max, C), 8));
    size_t bytes = (size_t)Rout_max * C * 8, pbytes = n_round_up(bytes, 4096);
    if (mode == 1 && opbp_budget(cfg) < 2 * pbytes) return 0;       /* a product holds A's transform and B's rows */
    int nth = cfg->threads ? cfg->threads : omp_get_max_threads();
    int mapped = 0; size_t mapb = 0;
    uint64_t *buf = opbp_alloc(pbytes, &mapped, &mapb);
    ooc_obj_t *SB = tmp->make(tmp, "sbhat_gpu", 3 * pbytes);
    resid_t RC, *rc = 0; uint64_t rb = 0;
    if (cfg->prime) { resid_init(&RC, cfg->prime); rc = &RC; }
    for (int pi = 0; pi < 3; pi++) {
        ogpu_load(buf, Rout_max * C, OGPU_P[pi], B, bn, 0, 0, 0, nth, pi == 0 ? rc : 0, &rb);
        if (!gpu_bailey_fwd(buf, l1, l2, Rb, Rout_max, pi)) {       /* declined: FLINT's PBP / the classic store instead */
            opbp_free(buf, mapped, mapb); ooc_obj_free(SB); return 0;
        }
        if (pbytes > bytes) memset((unsigned char *)buf + bytes, 0, pbytes - bytes);
        const size_t WC = (size_t)4 << 20;
        size_t nw = n_cdiv(pbytes, WC);
        #pragma omp parallel for num_threads(nth) schedule(dynamic, 1)
        for (size_t c = 0; c < nw; c++) {
            size_t off = c * WC, len = pbytes - off < WC ? pbytes - off : WC;
            ooc_obj_rw(SB, pi * pbytes + off, (unsigned char *)buf + off, len, 1);
        }
    }
    opbp_free(buf, mapped, mapb);
    H->SB = SB; H->pbp = 2;
    H->pbp_l1 = l1; H->pbp_l2 = l2; H->pbp_Rb = Rb; H->pbp_Rout_max = Rout_max;
    H->pbp_row_pbytes = pbytes;                           /* per prime (the GPU store has no packed rows) */
    H->pbp_pbytes = n_cdiv(3 * pbytes, H->P.np);          /* so that ooc_bhat_bytes (np * pbp_pbytes) counts the store */
    H->rb = rb; H->bn = bn; H->an_max = an_max; H->prime = cfg->prime; H->kf = kf;
    atomic_fetch_add(&OGPU_NBHAT, 1);
    return 1;
}

/* Z (an + bn limbs) = (A + addends) * B with the GPU transform store; 1 ok, -1 residue check failed */
static int ogpu_mul_bhat(ooc_obj_t *Z, ooc_obj_t *A, ulong an, ooc_bhat_t *H, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st)
{
    ulong l1 = H->pbp_l1, l2 = H->pbp_l2, R = n_pow2(l1), C = n_pow2(l2), bn = H->bn;
    ulong zn = an + bn, zlen = zn - 1;
    ulong Rout = n_min(H->pbp_Rout_max, n_min(R, n_round_up(n_cdiv(zlen, C), 8)));
    ulong Ra = n_min(R, n_cdiv(an, C)), nb = Rout * C;
    size_t rd = n_round_up(nb * 8, 4096), pstride = H->pbp_row_pbytes, zst = n_round_up(zlen * 8, 4096);
    int nth = cfg->threads ? cfg->threads : omp_get_max_threads();
    int mode = opbp_env();
    size_t budget = opbp_budget(cfg), ram_online = 2 * rd + 2 * zst;
    int online = mode == 2 || (mode != 3 && budget >= ram_online);
    ulong a0n = (cfg->a0n && cfg->a0n < an) ? cfg->a0n : an;
    resid_t RC, *rc = 0; uint64_t ra = 0, rz = 0;
    if (H->prime) { resid_init(&RC, H->prime); rc = &RC; }
    double t0 = ooc_now();
    size_t rd_sb0 = ooc_obj_read_bytes(H->SB);
    int ma = 0, mb = 0, mr = 0; size_t ba = 0, bb = 0, br = 0;
    uint64_t *abuf = opbp_alloc(rd, &ma, &ba), *bbuf = opbp_alloc(rd, &mb, &bb), *r01 = 0;
    ooc_obj_t *CS = 0;
    if (online) r01 = opbp_alloc(2 * zst, &mr, &br);
    else CS = tmp->make(tmp, "gpu_c", 2 * zst);
    for (int pi = 0; pi < 3; pi++) {
        uint64_t p = OGPU_P[pi];
        ogpu_load(abuf, nb, p, A, a0n, cfg->adds, cfg->addn, cfg->nadd, nth, pi == 0 ? rc : 0, &ra);
        ooc_obj_rw(H->SB, pi * pstride, bbuf, rd, 0);
        if (!gpu_bailey_fwd(abuf, l1, l2, Ra, Rout, pi) || !gpu_bailey_mul_inv(abuf, bbuf, l1, l2, Rout, pi)) {
            /* declined: the same transform on the CPU (the self-test checked the layouts agree) */
            ogpu_load(abuf, nb, p, A, a0n, cfg->adds, cfg->addn, cfg->nadd, nth, 0, 0);
            if (!gnref_fwd(abuf, l1, l2, Ra, Rout, p) || !gnref_mul_inv(abuf, bbuf, l1, l2, Rout, p)) {
                fprintf(stderr, "ogpu_mul_bhat: CPU fallback transform failed (an=%lu bn=%lu)\n", an, bn); exit(3); }
            atomic_fetch_add(&OGPU_NCPU, 1);
        }
        if (pi == 2) break;                               /* the last prime's residues stay in abuf */
        if (online) memcpy(r01 + (size_t)pi * (zst / 8), abuf, zlen * 8);
        else {
            const size_t WC = (size_t)4 << 20;
            size_t nw = n_cdiv(zst, WC);
            #pragma omp parallel for num_threads(nth) schedule(dynamic, 1)
            for (size_t c = 0; c < nw; c++) {
                size_t off = c * WC, len = zst - off < WC ? zst - off : WC;
                ooc_obj_rw(CS, pi * zst + off, (unsigned char *)abuf + off, len, 1);
            }
        }
    }
    opbp_free(bbuf, mb, bb);
    /* CRT in chunks of CH coefficients, low to high: chunk value (CH + 3 limbs) plus the 3-limb overhang of the
       chunks below it; its low CH limbs are final */
    const ulong CH = (ulong)1 << 20;
    uint64_t *zc = al4k((CH + 4) * 8), *c0b = online ? 0 : al4k(CH * 8), *c1b = online ? 0 : al4k(CH * 8);
    mp_limb_t ov[3] = {0, 0, 0};
    rcache_t rk = {0};
    int bad = 0;
    for (ulong c0 = 0; c0 < zlen; c0 += CH) {
        ulong len = n_min(CH, zlen - c0);
        const uint64_t *x0, *x1, *x2 = abuf + c0;
        if (online) { x0 = r01 + c0; x1 = r01 + zst / 8 + c0; }
        else { ooc_obj_rw(CS, c0 * 8, c0b, len * 8, 0); ooc_obj_rw(CS, zst + c0 * 8, c1b, len * 8, 0); x0 = c0b; x1 = c1b; }
        if (!gpu_crt3_carry(zc, len + 3, x0, x1, x2, len)) { gnref_crt3_carry(zc, len + 3, x0, x1, x2, len, OGPU_P); atomic_fetch_add(&OGPU_NCPU, 1); }
        if (mpn_add(zc, zc, len + 3, ov, 3)) bad = 1;
        int last = c0 + len == zlen;
        ulong wl = last ? zn - c0 : len;                  /* the last chunk: its limbs up to zn (zn = zlen + 1) */
        if (last) { for (ulong k = wl; k < len + 3; k++) if (zc[k]) bad = 1; }   /* the product has zn limbs */
        else memcpy(ov, zc + len, sizeof ov);
        if (c0 == 0 && OOC_FAULT == 1 && wl > 3) zc[3] ^= 1ull << 17;                 /* test hooks, as pass 3's */
        if (c0 == 0 && OOC_FAULT == 2 && !cfg->nofault) zc[0] ^= 1;
        if (rc) rz = r_addmod(rz, r_mulmod(resid_c(rc, zc, wl, &rk), r_powmod(rc->R[1], c0, rc->p), rc->p), rc->p);
        ooc_obj_rw(Z, c0 * 8, zc, wl * 8, 1);
    }
    flint_aligned_free(zc); if (c0b) flint_aligned_free(c0b); if (c1b) flint_aligned_free(c1b);
    opbp_free(abuf, ma, ba);
    if (r01) opbp_free(r01, mr, br);
    size_t io_c = CS ? dio(CS) : 0;
    if (CS) ooc_obj_free(CS);
    if (bad) { fprintf(stderr, "ogpu_mul_bhat: carry out of the product (an=%lu bn=%lu): INTEGRITY FAILURE\n", an, bn); return -1; }
    double t1 = ooc_now();
    size_t tot_io = io_c + dio(A) + dio(Z) + (H->SB->kind == 0 ? 0 : ooc_obj_read_bytes(H->SB) - rd_sb0);
    atomic_fetch_add(&OPBP_IOBYTES, tot_io);
    pthread_mutex_lock(&OPBP_STAT_M); OPBP_TIME += t1 - t0; pthread_mutex_unlock(&OPBP_STAT_M);
    atomic_fetch_add(&OGPU_NMUL, 1); if (online) atomic_fetch_add(&OGPU_NONLINE, 1);
    int ok = !rc || r_mulmod(ra, H->rb, rc->p) == rz;
    if (st) {
        st->ra = ra; st->rb = H->rb; st->rz = rz; st->checked = rc != 0; st->check_ok = ok;
        st->np = 3; st->bits = 64; st->l1 = l1; st->l2 = l2; st->Rout = Rout;
        st->t_pass1 = t1 - t0; st->t_pass2 = 0; st->t_pass3 = 0; st->t_fixup = 0;
        st->store_bytes = 3 * pstride; st->ram_bytes = online ? ram_online : 2 * rd;
        st->disk_bytes = online ? 0 : 2 * zst; st->io_bytes = tot_io;
    }
    if (!ok) { fprintf(stderr, "ogpu_mul_bhat: RESIDUE CHECK FAILED (an=%lu bn=%lu)\n", an, bn); return -1; }
    return 1;
}
#endif /* USE_CUDA */

static int opbp_bhat_build(ooc_bhat_t *H, ooc_obj_t *B, ulong bn, ulong an_max, ooc_tmp_t *tmp, const ooc_cfg_t *cfg)
{
    int mode = opbp_env();
    if (!mode) return 0;
#ifdef USE_CUDA
    if (ogpu_bhat_build(H, B, bn, an_max, tmp, cfg, mode)) return 1;   /* OOC_GPU=1: the 3-prime store when the shape fits */
#endif
    plan_t *P = &H->P;
    if (P->np < 4 || P->np > 8) return 0;

    ulong alen = n_cdiv(64 * an_max, P->bits), blen = n_cdiv(64 * bn, P->bits);
    ulong zlen_max = alen + blen - 1;
    ulong L = n_max(2 * LG_BLK_SZ, n_clog2(zlen_max));
    ulong l2 = n_max(LG_BLK_SZ, (L + 1) / 2);
    if (l2 > L - LG_BLK_SZ) l2 = L - LG_BLK_SZ;
    ulong l1 = L - l2;
    ulong R = n_pow2(l1), C = n_pow2(l2);
    ulong Rb = n_min(R, n_round_up(n_cdiv(blen, C), BLK_SZ));
    ulong Rout_max = n_min(R, n_round_up(n_cdiv(zlen_max, C), BLK_SZ));
    size_t buf_bytes = (size_t)Rout_max * C * sizeof(double);

    mpn_ctx_struct *ctx = P->ctx;
    for (ulong l = 0; l < P->np; l++)
        if (n_trailing_zeros(ctx->ffts[l].mod.n - 1) < L) return 0;
    if (mode == 1 && opbp_budget(cfg) < buf_bytes) return 0;

    int nth = opbp_threads(cfg);
    size_t row_raw = (size_t)(C / 32) * 25 * 8;
    size_t row_pbytes = n_round_up(row_raw, 4096);
    size_t pbytes = (size_t)Rout_max * row_pbytes;
    H->SB = tmp->make(tmp, "sbhat_pbp", P->np * pbytes);
    H->pbp = 1;
    H->pbp_l1 = l1; H->pbp_l2 = l2; H->pbp_Rb = Rb; H->pbp_Rout_max = Rout_max;
    H->pbp_row_pbytes = row_pbytes; H->pbp_pbytes = pbytes;

    opbp_run_take(buf_bytes);
    int mapped = 0; size_t mapb = 0;
    double *buf = opbp_alloc(buf_bytes, &mapped, &mapb);
    resid_t RC, *rc = 0; uint64_t rb = 0;
    if (cfg->prime) { resid_init(&RC, cfg->prime); rc = &RC; }
    const crt_data_struct *CD = ctx->crts + P->np - 1;

    for (ulong l = 0; l < P->np; l++) {
        sd_fft_ctx_struct *Q = ctx->ffts + l;
        sd_fft_ctx_fit_depth(Q, n_max(l1, l2));
        opbp_load_to_prime(buf, Rb * C, P->bits, Q, ctx->slow_two_pow_tab[l], B, bn, 0, 0, 0, nth, l == 0 ? rc : 0, &rb);
        opbp_col_fft_omp(Q, buf, l1, l2, Rb, Rout_max, nth);

        ulong m, cop = *crt_data_co_prime_red(CD, l);
        NMOD_RED2(m, cop >> (FLINT_BITS - L), cop << L, Q->mod);
        m = nmod_inv(m, Q->mod);
        vec8d mv = vec8d_set_d(vec1d_reduce_0n_to_pmhn((slong)m, Q->p));
        vec8d nv = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);

        /* Fused Row-FFT + Scale + Pack50 + 4096-aligned write directly from L2 cache */
        #pragma omp parallel num_threads(nth)
        {
            uint64_t *pk = al4k(row_pbytes);
            #pragma omp for schedule(dynamic, 1)
            for (ulong s = 0; s < Rout_max; s++) {
                double *row = buf + s * C;
                sd_fft_trunc(Q, row, l2, C, C);
                for (ulong j = 0; j < C; j += 8)
                    vec8d_store(row + j, vec8d_mulmod(vec8d_load(row + j), mv, nv, ninv));
                pack50(pk, row, C, Q);
                if (row_pbytes > row_raw) memset((unsigned char *)pk + row_raw, 0, row_pbytes - row_raw);
                ooc_obj_rw(H->SB, l * pbytes + s * row_pbytes, pk, row_pbytes, 1);
            }
            flint_aligned_free(pk);
        }
    }
    opbp_free(buf, mapped, mapb);
    opbp_run_give(buf_bytes);
    H->rb = rb; H->bn = bn; H->an_max = an_max; H->prime = cfg->prime; H->kf = ooc_kf(cfg);
    atomic_fetch_add(&OPBP_NBHAT, 1);
    return 1;
}

static int opbp_mul_bhat(ooc_obj_t *Z, ooc_obj_t *A, ulong an, ooc_bhat_t *H, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st)
{
#ifdef USE_CUDA
    if (H->pbp == 2) return ogpu_mul_bhat(Z, A, an, H, tmp, cfg, st);
#endif
    plan_t P = H->P;
    P.nofault = cfg->nofault;
    P.an = an; P.alen = n_cdiv(64 * an, P.bits); P.zlen = P.alen + P.blen - 1; P.zn = an + P.bn;
    ulong l1 = H->pbp_l1, l2 = H->pbp_l2;
    ulong R = n_pow2(l1), C = n_pow2(l2);
    ulong Ra = n_min(R, n_round_up(n_cdiv(P.alen, C), BLK_SZ));
    ulong Rout = n_min(H->pbp_Rout_max, n_round_up(n_cdiv(P.zlen, C), BLK_SZ));
    ulong ztrunc = n_round_up(P.zlen, BLK_SZ);
    size_t buf_bytes = (size_t)Rout * C * sizeof(double);
    int nth = opbp_threads(cfg);
    mpn_ctx_struct *ctx = P.ctx;
    const crt_data_struct *CD = ctx->crts + P.np - 1;
    ulong n = CD->coeff_len;

    int mode = opbp_env();
    int online_ok = opbp_online_headroom_ok(&P, ooc_kf(cfg));
    size_t ram_online = buf_bytes + (size_t)P.zlen * sizeof(uint32_t) + (size_t)(P.zn + 16) * sizeof(ulong);
    size_t budget = opbp_budget(cfg);
    int use_online = online_ok && ((mode == 2) || (mode != 3 && budget >= ram_online));

    resid_t RC, *rc = 0; uint64_t ra = 0, rz = 0;
    if (H->prime) { resid_init(&RC, H->prime); rc = &RC; }
    size_t run_need = use_online ? ram_online : buf_bytes;
    opbp_run_take(run_need);
    double t0 = ooc_now();
    size_t rd_sb0 = ooc_obj_read_bytes(H->SB);
    int map_b = 0; size_t mb_b = 0;
    double *buf = opbp_alloc(buf_bytes, &map_b, &mb_b);
    ulong a0n = (cfg->a0n && cfg->a0n < an) ? cfg->a0n : an;
    size_t io_c = 0;
    size_t row_pbytes = H->pbp_row_pbytes;

    /* Helper lambda-like macro for the fused Row-FFT + Stream-Bhat + PW-mul + Row-IFFT in L2 cache */
    #define OPBP_FUSED_ROWS(Q_, l_) do { \
        vec8d nv_ = vec8d_set_d((Q_)->p), ninv_ = vec8d_set_d((Q_)->pinv); \
        _Pragma("omp parallel num_threads(nth)") \
        { \
            uint64_t *pk_ = al4k(row_pbytes); \
            double *up_ = al4k(C * sizeof(double)); \
            _Pragma("omp for schedule(dynamic, 1)") \
            for (ulong s_ = 0; s_ < Rout; s_++) { \
                double *row_ = buf + s_ * C; \
                sd_fft_trunc((Q_), row_, l2, C, C); \
                ooc_obj_rw(H->SB, (l_) * H->pbp_pbytes + s_ * row_pbytes, pk_, row_pbytes, 0); \
                unpack50(up_, pk_, C); \
                for (ulong j_ = 0; j_ < C; j_ += 8) \
                    vec8d_store(row_ + j_, vec8d_mulmod(vec8d_load(row_ + j_), vec8d_load(up_ + j_), nv_, ninv_)); \
                sd_ifft_trunc((Q_), row_, l2, C); \
            } \
            flint_aligned_free(up_); \
            flint_aligned_free(pk_); \
        } \
    } while (0)

    if (use_online) {
        int map_z = 0, map_q = 0; size_t mb_z = 0, mb_q = 0;
        ulong *Zram = opbp_alloc((P.zn + 16) * sizeof(ulong), &map_z, &mb_z);
        uint32_t *qsum = opbp_alloc(P.zlen * sizeof(uint32_t), &map_q, &mb_q);
        if (!map_z) memset(Zram, 0, (P.zn + 16) * sizeof(ulong));
        if (!map_q) memset(qsum, 0, P.zlen * sizeof(uint32_t));
        ulong ztail[PBP_OVH]; memset(ztail, 0, sizeof ztail);

        for (ulong l = 0; l < P.np; l++) {
            sd_fft_ctx_struct *Q = ctx->ffts + l;
            sd_fft_ctx_fit_depth(Q, n_max(l1, l2));
            opbp_load_to_prime(buf, Ra * C, P.bits, Q, ctx->slow_two_pow_tab[l], A, a0n, cfg->adds, cfg->addn, cfg->nadd, nth, l == 0 ? rc : 0, &ra);
            opbp_col_fft_omp(Q, buf, l1, l2, Ra, Rout, nth);
            OPBP_FUSED_ROWS(Q, l);
            opbp_col_ifft_omp(Q, buf, l1, l2, Rout, nth);
            opbp_acc_omp(Zram, ztail, P.zn, qsum, buf, P.zlen, P.bits, P.np, crt_data_co_prime(CD, l), Q, nth);
        }
        opbp_sub_omp(Zram, ztail, P.zn, qsum, P.zlen, P.bits, P.np, crt_data_prod_primes(CD), nth);
        if (OOC_FAULT == 2 && !P.nofault) Zram[0] ^= 1;

        /* Stream Zram sequentially to Z once while computing residue */
        const ulong WCH = 524288; /* 4 MB chunks (1024 * 4096 B) */
        ulong nch = n_cdiv(P.zn, WCH);
        uint64_t rtot = 0;
        #pragma omp parallel num_threads(nth)
        {
            rcache_t rk = {0}; uint64_t myr = 0;
            #pragma omp for schedule(dynamic, 1)
            for (ulong ch = 0; ch < nch; ch++) {
                ulong w0 = ch * WCH, wl = n_min(WCH, P.zn - w0);
                if (rc) {
                    uint64_t pw = r_powmod(rc->R[1], w0, rc->p);
                    myr = r_addmod(myr, r_mulmod(resid_c(rc, Zram + w0, wl, &rk), pw, rc->p), rc->p);
                }
                ooc_obj_rw(Z, w0 * 8, Zram + w0, wl * 8, 1);
            }
            if (rc) { _Pragma("omp critical") rtot = r_addmod(rtot, myr, rc->p); }
        }
        rz = rtot;
        opbp_free(qsum, map_q, mb_q);
        opbp_free(Zram, map_z, mb_z);
        opbp_free(buf, map_b, mb_b);
        atomic_fetch_add(&OPBP_NONLINE, 1);
    } else {
        /* Streaming C_l mode: write packed inverse residues sequentially to temp store, then batched streaming CRT -> Z */
        size_t pbytes_z = n_round_up((size_t)(ztrunc / 32) * 25 * 8, 4096);
        ooc_obj_t *CS = tmp->make(tmp, "pbp_c", P.np * pbytes_z);
        for (ulong l = 0; l < P.np; l++) {
            sd_fft_ctx_struct *Q = ctx->ffts + l;
            sd_fft_ctx_fit_depth(Q, n_max(l1, l2));
            opbp_load_to_prime(buf, Ra * C, P.bits, Q, ctx->slow_two_pow_tab[l], A, a0n, cfg->adds, cfg->addn, cfg->nadd, nth, l == 0 ? rc : 0, &ra);
            opbp_col_fft_omp(Q, buf, l1, l2, Ra, Rout, nth);
            OPBP_FUSED_ROWS(Q, l);
            opbp_col_ifft_omp(Q, buf, l1, l2, Rout, nth);
            opbp_write_packed(CS, l * pbytes_z, buf, ztrunc, Q, nth);
        }
        opbp_free(buf, map_b, mb_b);

        /* Parallel batched streaming CRT in chunks of CH_C coeffs (multiple of BLK_SZ=256 and 4096B aligned limbs!) */
        const ulong CH_C = 16384;
        ulong nch = n_cdiv(P.zlen, CH_C);
        ulong ch_limbs = (CH_C * P.bits) / 64;
        ulong B = (ulong)(nth > 16 ? 16 : (nth < 1 ? 1 : nth));
        if (B > nch) B = nch;
        ulong *OH = calloc((B + 1) * n, sizeof(ulong));
        size_t zstride = n_round_up(ch_limbs + n + 8, 512); /* 4096B-aligned per batch slot for zero-bounce O_DIRECT! */
        ulong *zbatch = al4k(B * zstride * sizeof(ulong));
        ulong prev_oh[16]; memset(prev_oh, 0, sizeof prev_oh);
        uint64_t rtot = 0;

        for (ulong ch0 = 0; ch0 < nch; ch0 += B) {
            ulong nb = n_min(B, nch - ch0);
            #pragma omp parallel num_threads((int)nb)
            {
                double *dchunk = al4k(P.np * CH_C * sizeof(double));
                uint64_t *lpk = al4k((CH_C / 32) * 25 * 8 + 4096);
                #pragma omp for schedule(static, 1)
                for (ulong bi = 0; bi < nb; bi++) {
                    ulong ch = ch0 + bi;
                    ulong c0 = ch * CH_C, c1 = n_min(c0 + CH_C, P.zlen), nc = c1 - c0;
                    ulong nc_pad = n_round_up(nc, BLK_SZ);
                    ulong w0 = (c0 * P.bits) / 64;
                    int last = (ch + 1 == nch);
                    ulong wlen = last ? (P.zn > w0 ? P.zn - w0 : 0) : n_min(ch_limbs, P.zn > w0 ? P.zn - w0 : 0);
                    for (ulong l = 0; l < P.np; l++) {
                        size_t off = l * pbytes_z + (size_t)(c0 / 32) * 25 * 8;
                        size_t len = n_round_up((size_t)(nc_pad / 32) * 25 * 8, 4096);
                        ooc_obj_rw(CS, off, lpk, len, 0);
                        unpack50(dchunk + l * CH_C, lpk, nc_pad);
                    }
                    ulong *oh_cur = OH + bi * n;
                    ulong *oh_arg = last ? NULL : oh_cur;
                    ulong stop_e = nc_pad;
                    if (last) {
                        stop_e = (wlen >= n + 1) ? (((wlen - (n + 1)) * 64 / P.bits) & ~(ulong)(BLK_SZ - 1)) : 0;
                        if (stop_e > nc) stop_e = nc & ~(ulong)(BLK_SZ - 1);
                    }
                    P.from_ffts(zbatch + bi * zstride, last ? wlen : ch_limbs, nc, ctx->ffts, dchunk, CH_C, ctx->crts, P.bits, 0, stop_e, oh_arg);
                }
                flint_aligned_free(lpk);
                flint_aligned_free(dchunk);
            }
            for (ulong bi = 0; bi < nb; bi++) {
                ulong ch = ch0 + bi;
                ulong c0 = ch * CH_C, w0 = (c0 * P.bits) / 64;
                int last = (ch + 1 == nch);
                ulong wlen = last ? (P.zn > w0 ? P.zn - w0 : 0) : n_min(ch_limbs, P.zn > w0 ? P.zn - w0 : 0);
                ulong *zb = zbatch + bi * zstride;
                ulong *oh_cur = OH + bi * n;
                if (ch > 0 && wlen > 0) {
                    ulong al = n_min(n, wlen);
                    unsigned char cf = flint_mpn_add_inplace_c(zb, al, prev_oh, al, 0);
                    for (ulong k = al; cf && k < wlen; k++) cf = (++zb[k] == 0);
                    if (cf && !last) {
                        unsigned char cf2 = 1;
                        for (ulong k = 0; cf2 && k < n; k++) cf2 = (++oh_cur[k] == 0);
                    }
                }
                if (!last) memcpy(prev_oh, oh_cur, n * sizeof(ulong));
                if (OOC_FAULT == 2 && !P.nofault && ch == 0 && wlen > 0) zb[0] ^= 1;
            }
            #pragma omp parallel num_threads((int)nb)
            {
                rcache_t rk = {0}; uint64_t myr = 0;
                #pragma omp for schedule(static, 1)
                for (ulong bi = 0; bi < nb; bi++) {
                    ulong ch = ch0 + bi;
                    ulong c0 = ch * CH_C, w0 = (c0 * P.bits) / 64;
                    int last = (ch + 1 == nch);
                    ulong wlen = last ? (P.zn > w0 ? P.zn - w0 : 0) : n_min(ch_limbs, P.zn > w0 ? P.zn - w0 : 0);
                    ulong *zb = zbatch + bi * zstride;
                    if (wlen > 0) {
                        if (rc) {
                            uint64_t pw = r_powmod(rc->R[1], w0, rc->p);
                            myr = r_addmod(myr, r_mulmod(resid_c(rc, zb, wlen, &rk), pw, rc->p), rc->p);
                        }
                        ooc_obj_rw(Z, w0 * 8, zb, wlen * 8, 1);
                    }
                }
                if (rc) { _Pragma("omp critical") rtot = r_addmod(rtot, myr, rc->p); }
            }
        }
        rz = rtot;
        io_c = dio(CS);
        flint_aligned_free(zbatch); free(OH);
        ooc_obj_free(CS);
        atomic_fetch_add(&OPBP_NSTREAM, 1);
    }
    #undef OPBP_FUSED_ROWS

    double t1 = ooc_now();
    opbp_run_give(run_need);
    size_t tot_io = io_c + dio(A) + dio(Z) + (H->SB->kind == 0 ? 0 : ooc_obj_read_bytes(H->SB) - rd_sb0);
    atomic_fetch_add(&OPBP_IOBYTES, tot_io);
    pthread_mutex_lock(&OPBP_STAT_M); OPBP_TIME += t1 - t0; pthread_mutex_unlock(&OPBP_STAT_M);

    int ok = !rc || r_mulmod(ra, H->rb, rc->p) == rz;
    if (st) {
        st->ra = ra; st->rb = H->rb; st->rz = rz; st->checked = rc != 0; st->check_ok = ok;
        st->np = P.np; st->bits = P.bits; st->l1 = l1; st->l2 = l2; st->Rout = Rout;
        st->t_pass1 = t1 - t0; st->t_pass2 = 0; st->t_pass3 = 0; st->t_fixup = 0;
        st->store_bytes = P.np * H->pbp_pbytes; st->ram_bytes = use_online ? ram_online : buf_bytes;
        st->disk_bytes = use_online ? 0 : P.np * n_round_up((size_t)(ztrunc / 32) * 25 * 8, 4096);
        st->io_bytes = tot_io;
    }
    if (!ok) { fprintf(stderr, "opbp_mul_bhat: RESIDUE CHECK FAILED (an=%lu bn=%lu)\n", an, P.bn); return -1; }
    return 1;
}
