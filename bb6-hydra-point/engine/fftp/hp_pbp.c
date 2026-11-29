/* hp_pbp.c: Fast parallel Prime-by-Prime Online-CRT integer multiply.
 * Included by fftp/kernels.c (after hp_mul.c, sharing hp_ctx(), hp_pick(), crt_data_*).
 * Scratch memory: ~1.0x output bytes (vs FLINT's ~11.4x), 100% bit-exact for np = 4..8. */
#ifndef HP_PBP_C
#define HP_PBP_C

#include <sys/mman.h>
#include "hp_pbp.h"

extern void pbp_sd_fft_trunc_mt(sd_fft_ctx_t Q, double *d, ulong L, ulong itrunc, ulong otrunc,
                                thread_pool_handle *handles, slong nhandles);
extern void pbp_sd_ifft_trunc_mt(sd_fft_ctx_t Q, double *d, ulong L, ulong trunc,
                                 thread_pool_handle *handles, slong nhandles);

/* ---- 4-step Bailey helpers for depth > 20 (keeps FLINT w2tab <= 32 MB and cuts abuf/bbuf to Rout*C) ---- */
static inline ulong pbp_tidx(ulong L, ulong i) { return L >= 4 ? ((i & ~(ulong)15) | ((i >> 2) & 3) | ((i & 3) << 2)) : i; }
static inline ulong pbp_brev(ulong x, ulong b) { ulong r = 0; for (ulong k = 0; k < b; k++) { r = (r << 1) | (x & 1); x >>= 1; } return r; }
static inline double pbp_tod(ulong x, double p) { return vec1d_reduce_0n_to_pmhn((double)x, p); }
static inline void pbp_tr8(double *const *out, const double *const *in)
{
    double b[8][8];
    for (int k = 0; k < 8; k++) memcpy(b[k], in[k], 64);
    for (int i = 0; i < 8; i++) for (int k = 0; k < 8; k++) out[i][k] = b[k][i];
}

typedef struct {
    sd_fft_ctx_struct *Q;
    double *buf;
    const double *zeta;
    const ulong *zeta_u;
    ulong l1, l2, R, C, Rx, Rout, m0, m1;
    int inv;
} pbp_bcol_job_t;

static void pbp_bcol_worker(void *v)
{
    pbp_bcol_job_t *J = (pbp_bcol_job_t *)v;
    sd_fft_ctx_struct *Q = J->Q;
    double *buf = J->buf;
    const double *zeta = J->zeta;
    const ulong *zeta_u = J->zeta_u;
    ulong l1 = J->l1, R = J->R, C = J->C, Rx = J->Rx, Rout = J->Rout;
    double *col = (double *)flint_aligned_alloc(4096, n_round_up(8 * R * sizeof(double), 4096));
    double *cur = (double *)flint_aligned_alloc(64, n_round_up(Rout * sizeof(double), 64));
    vec8d nv = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);

    for (ulong m = J->m0; m < J->m1; m += 64) {
        ulong mend = n_min(m + 64, J->m1);
        for (ulong s = 0; s < Rout; s++)
            cur[s] = pbp_tod(nmod_pow_ui(zeta_u[s], m, Q->mod), Q->p);
        for (ulong mc = m; mc < mend; mc += 8) {
            if (!J->inv) {
                for (ulong r = 0; r < Rx; r += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = buf + (r + k) * C + mc; out[k] = col + k * R + r; }
                    pbp_tr8(out, in);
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
                    pbp_tr8(out, in);
                }
            } else {
                for (ulong s = 0; s < Rout; s += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = buf + (s + k) * C + mc; out[k] = col + k * R + s; }
                    pbp_tr8(out, in);
                }
                for (int k = 0; k < 8; k++) {
                    double *x = col + k * R;
                    for (ulong s = 0; s < Rout; s += 8) {
                        vec8d cv = vec8d_load(cur + s);
                        vec8d_store(x + s, vec8d_mulmod(vec8d_load(x + s), cv, nv, ninv));
                        vec8d_store(cur + s, vec8d_mulmod(cv, vec8d_load(zeta + s), nv, ninv));
                    }
                }
                for (int k = 0; k < 8; k++)
                    sd_ifft_trunc(Q, col + k * R, l1, Rout);
                for (ulong r = 0; r < Rout; r += 8) {
                    const double *in[8]; double *out[8];
                    for (int k = 0; k < 8; k++) { in[k] = col + k * R + r; out[k] = buf + (r + k) * C + mc; }
                    pbp_tr8(out, in);
                }
            }
        }
    }
    flint_aligned_free(cur);
    flint_aligned_free(col);
}

typedef struct {
    sd_fft_ctx_struct *Q;
    double *abuf, *bbuf;
    ulong l2, C, s0, s1;
    double scale;
} pbp_brow_job_t;

static void pbp_brow_worker(void *v)
{
    pbp_brow_job_t *J = (pbp_brow_job_t *)v;
    sd_fft_ctx_struct *Q = J->Q;
    ulong l2 = J->l2, C = J->C;
    vec8d nv = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv), sv = vec8d_set_d(J->scale);
    for (ulong s = J->s0; s < J->s1; s++) {
        double *ra = J->abuf + s * C, *rb = J->bbuf + s * C;
        sd_fft_trunc(Q, ra, l2, C, C);
        sd_fft_trunc(Q, rb, l2, C, C);
        for (ulong j = 0; j < C; j += 8) {
            vec8d x = vec8d_mulmod(vec8d_load(ra + j), vec8d_load(rb + j), nv, ninv);
            vec8d_store(ra + j, vec8d_mulmod(x, sv, nv, ninv));
        }
        sd_ifft_trunc(Q, ra, l2, C);
    }
}

static void pbp_bailey_col_mt(sd_fft_ctx_struct *Q, double *buf, const double *zeta, const ulong *zeta_u,
                              ulong l1, ulong l2, ulong Rx, ulong Rout, int inv,
                              thread_pool_handle *handles, slong nhandles)
{
    ulong R = n_pow2(l1), C = n_pow2(l2);
    ulong nblk = C / 64;
    ulong nth = (ulong)(nhandles + 1);
    if (nth > nblk) { nth = nblk; nhandles = (slong)nth - 1; }
    if (nth > 64) { nth = 64; nhandles = 63; }
    pbp_bcol_job_t jobs[64];
    for (ulong t = 0; t < nth; t++) {
        jobs[t] = (pbp_bcol_job_t){Q, buf, zeta, zeta_u, l1, l2, R, C, Rx, Rout,
                                   ((t * nblk) / nth) * 64, (((t + 1) * nblk) / nth) * 64, inv};
    }
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_bcol_worker, &jobs[i]);
    pbp_bcol_worker(&jobs[0]);
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);
}

static void pbp_bailey_row_mt(sd_fft_ctx_struct *Q, double *abuf, double *bbuf, ulong l2, ulong Rout, double scale,
                              thread_pool_handle *handles, slong nhandles)
{
    ulong C = n_pow2(l2);
    ulong nth = (ulong)(nhandles + 1);
    if (nth > Rout) { nth = Rout; nhandles = (slong)nth - 1; }
    if (nth > 64) { nth = 64; nhandles = 63; }
    pbp_brow_job_t jobs[64];
    for (ulong t = 0; t < nth; t++) {
        jobs[t] = (pbp_brow_job_t){Q, abuf, bbuf, l2, C, (t * Rout) / nth, ((t + 1) * Rout) / nth, scale};
    }
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_brow_worker, &jobs[i]);
    pbp_brow_worker(&jobs[0]);
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);
}

static void *pbp_alloc(size_t bytes, int *mapped, size_t *mapb)
{
    if (bytes >= ((size_t)64 << 20)) {
        size_t sz = n_round_up(bytes, (size_t)2 << 20);
        void *p = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            madvise(p, sz, MADV_HUGEPAGE);
            *mapped = 1; *mapb = sz;
            return p;
        }
    }
    *mapped = 0; *mapb = 0;
    return flint_aligned_alloc(4096, n_round_up(bytes ? bytes : 1, 4096));
}
static void pbp_free(void *p, int mapped, size_t mapb)
{
    if (!p) return;
    if (mapped) munmap(p, mapb);
    else flint_aligned_free(p);
}

/* ---- Parallel single-prime conversion (using FLINT's slow_two_pow_tab) ---- */
typedef struct {
    const sd_fft_ctx_struct *Q;
    double *out;
    const uint32_t *a32;
    ulong an32, bits, iq0, iq1;
    const double *two_pow;
} pbp_to_job_t;

static void pbp_to_worker(void *v)
{
    pbp_to_job_t *J = (pbp_to_job_t *)v;
    const sd_fft_ctx_struct *Q = J->Q;
    double *z = J->out;
    const uint32_t *a = J->a32;
    const ulong bits = J->bits;
    const double *two_pow = J->two_pow;
    vec8d p = vec8d_set_d(Q->p), pinv = vec8d_set_d(Q->pinv);
    const ulong step8 = (BLK_SZ / 8 / 32) * bits;

    for (ulong iq = J->iq0; iq < J->iq1; iq++) {
        double *zI = sd_fft_ctx_blk_index(z, iq);
        ulong base_k = iq * (BLK_SZ / 32) * bits;
        for (ulong ir = 0; ir < BLK_SZ / 8; ir++) {
            ulong k = base_k + (ir * bits) / 32;
            ulong j = (ir * bits) % 32;
            vec8d ak = vec8d_set_d8(
                a[k + 0 * step8] >> j, a[k + 1 * step8] >> j,
                a[k + 2 * step8] >> j, a[k + 3 * step8] >> j,
                a[k + 4 * step8] >> j, a[k + 5 * step8] >> j,
                a[k + 6 * step8] >> j, a[k + 7 * step8] >> j);
            vec8d X = ak;
            k++; j = 32 - j;
            while (j + 32 <= bits) {
                ak = vec8d_set_d8(
                    a[k + 0 * step8], a[k + 1 * step8],
                    a[k + 2 * step8], a[k + 3 * step8],
                    a[k + 4 * step8], a[k + 5 * step8],
                    a[k + 6 * step8], a[k + 7 * step8]);
                X = vec8d_add(X, vec8d_mulmod(ak, vec8d_set_d(two_pow[j]), p, pinv));
                k++; j += 32;
            }
            if (bits - j != 0) {
                ulong lsh = 32 - (bits - j);
                ak = vec8d_set_d8(
                    a[k + 0 * step8] << lsh, a[k + 1 * step8] << lsh,
                    a[k + 2 * step8] << lsh, a[k + 3 * step8] << lsh,
                    a[k + 4 * step8] << lsh, a[k + 5 * step8] << lsh,
                    a[k + 6 * step8] << lsh, a[k + 7 * step8] << lsh);
                X = vec8d_add(X, vec8d_mulmod(ak, vec8d_set_d(two_pow[bits - 32]), p, pinv));
            }
            X = vec8d_reduce_to_pm1n(X, p, pinv);
            zI[ir + 0 * BLK_SZ / 8] = vec8d_get_index(X, 0);
            zI[ir + 1 * BLK_SZ / 8] = vec8d_get_index(X, 1);
            zI[ir + 2 * BLK_SZ / 8] = vec8d_get_index(X, 2);
            zI[ir + 3 * BLK_SZ / 8] = vec8d_get_index(X, 3);
            zI[ir + 4 * BLK_SZ / 8] = vec8d_get_index(X, 4);
            zI[ir + 5 * BLK_SZ / 8] = vec8d_get_index(X, 5);
            zI[ir + 6 * BLK_SZ / 8] = vec8d_get_index(X, 6);
            zI[ir + 7 * BLK_SZ / 8] = vec8d_get_index(X, 7);
        }
    }
}

static void pbp_to_one_prime_mt(double *out, ulong ztrunc, const ulong *a_, ulong an_,
                                ulong bits, const sd_fft_ctx_struct *Q, const double *two_pow,
                                thread_pool_handle *handles, slong nhandles)
{
    const uint32_t *a = (const uint32_t *)a_;
    ulong an = 2 * an_;
    ulong i_stop_easy = (32 * an > 33) ? n_min(ztrunc, (32 * an - 33) / bits) : 0;
    ulong iq_stop_easy = i_stop_easy / BLK_SZ;
    ulong nblk = ztrunc / BLK_SZ;

    if (iq_stop_easy > 0) {
        ulong nth = (ulong)(nhandles + 1);
        if (iq_stop_easy < nth) { nth = iq_stop_easy; nhandles = (slong)nth - 1; }
        if (nth > 64) { nth = 64; nhandles = 63; }
        pbp_to_job_t jobs[64];
        for (ulong t = 0; t < nth; t++) {
            jobs[t] = (pbp_to_job_t){Q, out, a, an, bits,
                                     (t * iq_stop_easy) / nth, ((t + 1) * iq_stop_easy) / nth, two_pow};
        }
        for (slong i = nhandles; i > 0; i--)
            thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_to_worker, &jobs[i]);
        pbp_to_worker(&jobs[0]);
        for (slong i = nhandles; i > 0; i--)
            thread_pool_wait(global_thread_pool, handles[i - 1]);
    }

    /* Hard tail blocks + trailing zeros */
    vec1d p = vec1d_set_d(Q->p), pinv = vec1d_set_d(Q->pinv);
    for (ulong iq = iq_stop_easy; iq < nblk; iq++) {
        double *zI = sd_fft_ctx_blk_index(out, iq);
        ulong first_k = (iq * BLK_SZ * bits) / 32;
        if (first_k >= an) {
            memset(zI, 0, BLK_SZ * sizeof(double));
            continue;
        }
        for (ulong ir = 0; ir < BLK_SZ; ir++) {
            ulong k = ((iq * BLK_SZ + ir) * bits) / 32;
            ulong j = ((iq * BLK_SZ + ir) * bits) % 32;
            vec1d X = vec1d_set_d((k < an) ? (a[k] >> j) : 0u);
            k++; j = 32 - j;
            while (j + 32 <= bits) {
                if (k < an) X = vec1d_add(X, vec1d_mulmod((double)a[k], two_pow[j], p, pinv));
                k++; j += 32;
            }
            if (bits - j != 0 && k < an) {
                uint32_t v = a[k] << (32 - (bits - j));
                X = vec1d_add(X, vec1d_mulmod((double)v, two_pow[bits - 32], p, pinv));
            }
            zI[ir] = vec1d_reduce_to_pm1n(X, p, pinv);
        }
    }
}

/* ---- Parallel pointwise multiply + scale ---- */
typedef struct {
    double *a;
    const double *b;
    double p, pinv, scale;
    ulong j0, j1;
} pbp_pw_job_t;

static void pbp_pw_worker(void *v)
{
    pbp_pw_job_t *J = (pbp_pw_job_t *)v;
    vec8d nv = vec8d_set_d(J->p), ninv = vec8d_set_d(J->pinv), mv = vec8d_set_d(J->scale);
    double *a = J->a; const double *b = J->b;
    for (ulong j = J->j0; j < J->j1; j += 8) {
        vec8d x = vec8d_mulmod(vec8d_load(a + j), vec8d_load(b + j), nv, ninv);
        vec8d_store(a + j, vec8d_mulmod(x, mv, nv, ninv));
    }
}

/* ---- Fast unrolled direct-to-Z prime accumulation + parallel sub_q ---- */
#define PBP_OVH 16

static inline ulong pbp_d2u(double x) {
    union { double d; uint64_t u; } v = {x + 0x1p52};
    return (ulong)(v.u & (((uint64_t)1 << 52) - 1));
}

static inline void pbp_add_ovh(ulong *ovh, ulong idx, ulong val)
{
    unsigned char cf = _addcarry_ulong(0, ovh[idx], val, &ovh[idx]);
    for (ulong k = idx + 1; cf && k < PBP_OVH; k++)
        cf = _addcarry_ulong(cf, ovh[k], 0, &ovh[k]);
}

typedef struct {
    ulong *z;
    ulong w0, w1;
    ulong ovh[PBP_OVH];
    uint32_t *qsum;
    const double *abuf;
    ulong i0, i1, bits;
    const ulong *Ml;
    const sd_fft_ctx_struct *Q;
    ulong N, M;
} pbp_acc_job_t;

#define DEFINE_PBP_ACC(NN, MM) \
static void pbp_acc_worker_##NN##_##MM(void *v) \
{ \
    pbp_acc_job_t *J = (pbp_acc_job_t *)v; \
    ulong *restrict z = J->z; \
    const ulong w1 = J->w1, bits = J->bits; \
    ulong *restrict ovh = J->ovh; \
    memset(ovh, 0, PBP_OVH * sizeof(ulong)); \
    uint32_t *restrict qsum = J->qsum; \
    const double *restrict abuf = J->abuf; \
    const ulong *restrict Ml = J->Ml; \
    const double pd = J->Q->p, pinv = J->Q->pinv; \
    const double inv_p_q28 = (double)(1ULL << 28) / pd; \
    vec8d vpd = vec8d_set_d(pd), vpinv = vec8d_set_d(pinv), vinvq = vec8d_set_d(inv_p_q28); \
    const ulong i0 = J->i0, i1 = J->i1; \
    ulong i = i0; \
    for (; i + 8 <= i1; i += 8) { \
        double ud[8] __attribute__((aligned(64))); \
        double qd[8] __attribute__((aligned(64))); \
        vec8d xv = vec8d_reduce_to_0n(vec8d_load(abuf + i), vpd, vpinv); \
        vec8d_store(ud, xv); \
        vec8d_store(qd, vec8d_mul(xv, vinvq)); \
        for (int s = 0; s < 8; s++) { \
            ulong idx_i = i + (ulong)s; \
            qsum[idx_i] += (uint32_t)qd[s]; \
            ulong u = pbp_d2u(ud[s]); \
            if (!u) continue; \
            ulong r[NN + 1], t[NN + 1]; \
            CAT3(_big_mul, NN, MM)(r, t, (ulong *)Ml, u); \
            { unsigned char mc_ = 0; for (ulong k = 1; k < NN; k++) mc_ = _addcarry_ulong(mc_, r[k], t[k], &r[k]); } \
            ulong toff = (idx_i * bits) >> 6; \
            unsigned tshift = (unsigned)((idx_i * bits) & 63); \
            ulong m_add = NN; \
            if (tshift) { \
                r[NN] = r[NN - 1] >> (64 - tshift); \
                for (ulong k = NN; k >= 2; k--) r[k - 1] = (r[k - 1] << tshift) | (r[k - 2] >> (64 - tshift)); \
                r[0] <<= tshift; \
                m_add = NN + 1; \
            } \
            if (toff + m_add <= w1) { \
                unsigned char cf = 0; \
                for (ulong k = 0; k < m_add; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]); \
                if (__builtin_expect(cf, 0)) { \
                    ulong k = toff + m_add; \
                    while (cf && k < w1) { cf = (++z[k] == 0); k++; } \
                    if (cf) pbp_add_ovh(ovh, 0, 1); \
                } \
            } else { \
                unsigned char cf = 0; \
                ulong k = 0; \
                for (; toff + k < w1 && k < m_add; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]); \
                for (; k < m_add; k++) { \
                    ulong oi = (toff + k) - w1; \
                    cf = _addcarry_ulong(cf, ovh[oi], r[k], &ovh[oi]); \
                } \
                if (cf) pbp_add_ovh(ovh, (toff + m_add) - w1, 1); \
            } \
        } \
    } \
    for (; i < i1; i++) { \
        double xv = vec1d_reduce_to_0n(abuf[i], pd, pinv); \
        qsum[i] += (uint32_t)(xv * inv_p_q28); \
        ulong u = pbp_d2u(xv); \
        if (!u) continue; \
        ulong r[NN + 1], t[NN + 1]; \
        CAT3(_big_mul, NN, MM)(r, t, (ulong *)Ml, u); \
        { unsigned char mc_ = 0; for (ulong k = 1; k < NN; k++) mc_ = _addcarry_ulong(mc_, r[k], t[k], &r[k]); } \
        ulong toff = (i * bits) >> 6; \
        unsigned tshift = (unsigned)((i * bits) & 63); \
        ulong m_add = NN; \
        if (tshift) { \
            r[NN] = r[NN - 1] >> (64 - tshift); \
            for (ulong k = NN; k >= 2; k--) r[k - 1] = (r[k - 1] << tshift) | (r[k - 2] >> (64 - tshift)); \
            r[0] <<= tshift; \
            m_add = NN + 1; \
        } \
        if (toff + m_add <= w1) { \
            unsigned char cf = 0; \
            for (ulong k = 0; k < m_add; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]); \
            if (__builtin_expect(cf, 0)) { \
                ulong k = toff + m_add; \
                while (cf && k < w1) { cf = (++z[k] == 0); k++; } \
                if (cf) pbp_add_ovh(ovh, 0, 1); \
            } \
        } else { \
            unsigned char cf = 0; \
            ulong k = 0; \
            for (; toff + k < w1 && k < m_add; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]); \
            for (; k < m_add; k++) { \
                ulong oi = (toff + k) - w1; \
                cf = _addcarry_ulong(cf, ovh[oi], r[k], &ovh[oi]); \
            } \
            if (cf) pbp_add_ovh(ovh, (toff + m_add) - w1, 1); \
        } \
    } \
}

DEFINE_PBP_ACC(4, 3)
DEFINE_PBP_ACC(4, 4)
DEFINE_PBP_ACC(5, 4)
DEFINE_PBP_ACC(6, 5)
DEFINE_PBP_ACC(7, 6)
#undef DEFINE_PBP_ACC

static void (*pbp_acc_tab[5])(void *) = {
    pbp_acc_worker_4_3, pbp_acc_worker_4_4, pbp_acc_worker_5_4,
    pbp_acc_worker_6_5, pbp_acc_worker_7_6
};

/* ---- Parallel sub_q: subtract qi * Mprod ---- */
typedef struct {
    ulong *z;
    ulong w0, w1;
    ulong ovh[PBP_OVH]; /* positive amount to subtract starting at w1 */
    const uint32_t *qsum;
    ulong i0, i1, bits;
    const ulong *Mprod;
} pbp_sub_job_t;

#define DEFINE_PBP_SUB(NN) \
static void pbp_sub_worker_##NN(void *v) \
{ \
    pbp_sub_job_t *J = (pbp_sub_job_t *)v; \
    ulong *restrict z = J->z; \
    const ulong w1 = J->w1, bits = J->bits; \
    ulong *restrict ovh = J->ovh; \
    memset(ovh, 0, PBP_OVH * sizeof(ulong)); \
    const uint32_t *restrict qsum = J->qsum; \
    const ulong *restrict Mp = J->Mprod; \
    ulong qM[9][NN]; \
    memset(qM[0], 0, NN * sizeof(ulong)); \
    for (int q = 1; q <= 8; q++) { \
        unsigned __int128 c = 0; \
        for (ulong k = 0; k < NN; k++) { c += (unsigned __int128)(ulong)q * Mp[k]; qM[q][k] = (ulong)c; c >>= 64; } \
    } \
    for (ulong i = J->i0; i < J->i1; i++) { \
        ulong qi = (ulong)((qsum[i] + 16U) >> 28); \
        if (!qi) continue; \
        ulong r[NN + 1]; \
        if (__builtin_expect(qi <= 8, 1)) { for (ulong k = 0; k < NN; k++) r[k] = qM[qi][k]; } \
        else { unsigned __int128 c = 0; for (ulong k = 0; k < NN; k++) { c += (unsigned __int128)qi * Mp[k]; r[k] = (ulong)c; c >>= 64; } } \
        ulong toff = (i * bits) >> 6; \
        unsigned tshift = (unsigned)((i * bits) & 63); \
        ulong m_sub = NN; \
        if (tshift) { \
            r[NN] = r[NN - 1] >> (64 - tshift); \
            for (ulong k = NN; k >= 2; k--) r[k - 1] = (r[k - 1] << tshift) | (r[k - 2] >> (64 - tshift)); \
            r[0] <<= tshift; \
            m_sub = NN + 1; \
        } \
        if (toff + m_sub <= w1) { \
            unsigned char bw = 0; \
            for (ulong k = 0; k < m_sub; k++) bw = _subborrow_ulong(bw, z[toff + k], r[k], &z[toff + k]); \
            if (__builtin_expect(bw, 0)) { \
                ulong k = toff + m_sub; \
                while (bw && k < w1) { ulong old = z[k]; z[k] = old - 1; bw = (old == 0); k++; } \
                if (bw) pbp_add_ovh(ovh, 0, 1); \
            } \
        } else { \
            unsigned char bw = 0; \
            ulong k = 0; \
            for (; toff + k < w1 && k < m_sub; k++) bw = _subborrow_ulong(bw, z[toff + k], r[k], &z[toff + k]); \
            for (; k < m_sub; k++) { \
                ulong oi = (toff + k) - w1; \
                unsigned char cf = _addcarry_ulong(bw, ovh[oi], r[k], &ovh[oi]); \
                bw = cf; \
            } \
            if (bw) pbp_add_ovh(ovh, (toff + m_sub) - w1, 1); \
        } \
    } \
}

DEFINE_PBP_SUB(4)
DEFINE_PBP_SUB(5)
DEFINE_PBP_SUB(6)
DEFINE_PBP_SUB(7)
#undef DEFINE_PBP_SUB

static void (*pbp_sub_tab[5])(void *) = {
    pbp_sub_worker_4, pbp_sub_worker_4, pbp_sub_worker_5,
    pbp_sub_worker_6, pbp_sub_worker_7
};

/* Select best fft_small profile with 1% safety headroom on bn_bound so c_i / M < 0.99 < 1 - 2^-24 ALWAYS. */
static int pbp_pick(const mpn_ctx_struct *R, ulong an, ulong bn, ulong *np, ulong *bits)
{
    double best = 1e300; int bi = -1;
    ulong mn = n_min(an, bn);
    for (ulong i = 0; i < R->profiles_size; i++) {
        ulong bnd = (R->profiles[i].bn_bound / 100) * 99;
        if (mn > bnd) continue;
        ulong b = R->profiles[i].bits, p = R->profiles[i].np;
        if (p < 4 || p > 8) continue;
        ulong zlen = n_cdiv(64 * an, b) + n_cdiv(64 * bn, b) - 1;
        ulong ztrunc = n_round_up(zlen, BLK_SZ);
        ulong depth = n_max(LG_BLK_SZ, n_clog2(ztrunc));
        double ratio = (double)ztrunc / (double)n_pow2(depth);
        double score = (1 - 0.25 * ratio) * p * depth * ztrunc;
        if (score < best) { best = score; bi = (int)i; }
    }
    if (bi < 0) return 0;
    *np = R->profiles[bi].np; *bits = R->profiles[bi].bits;
    return 1;
}

int hp_pbp_mul_ex(unsigned long *z, const unsigned long *a, unsigned long an,
                  const unsigned long *b, unsigned long bn, int max_threads, size_t *scr_out)
{
    if (!an || !bn) { if (an + bn) memset(z, 0, (an + bn) * sizeof(ulong)); return 1; }
    mpn_ctx_struct *R = hp_ctx();
    ulong np, bits;
    if (!pbp_pick(R, an, bn, &np, &bits)) return 0;

    ulong zn = an + bn;
    ulong alen = n_cdiv(64 * an, bits), blen = n_cdiv(64 * bn, bits), zlen = alen + blen - 1;
    ulong atrunc = n_round_up(alen, BLK_SZ), btrunc = n_round_up(blen, BLK_SZ), ztrunc = n_round_up(zlen, BLK_SZ);
    ulong depth = n_max(LG_BLK_SZ, n_clog2(ztrunc));
    int use_bailey = (depth > 20);
    ulong l1 = 0, l2 = 0, Rb_row = 0, Ra_row = 0, Rout_row = 0, C_col = 0;
    ulong stride;
    if (use_bailey) {
        l2 = n_max(LG_BLK_SZ, (depth + 1) / 2);
        if (l2 > depth - LG_BLK_SZ) l2 = depth - LG_BLK_SZ;
        l1 = depth - l2;
        ulong R_row = n_pow2(l1);
        C_col = n_pow2(l2);
        Ra_row = n_min(R_row, n_round_up(n_cdiv(alen, C_col), BLK_SZ));
        Rb_row = n_min(R_row, n_round_up(n_cdiv(blen, C_col), BLK_SZ));
        Rout_row = n_min(R_row, n_round_up(n_cdiv(zlen, C_col), BLK_SZ));
        stride = n_round_up(Rout_row * C_col, 128);
    } else {
        stride = n_round_up(sd_fft_ctx_data_size(depth), 128);
    }
    const crt_data_struct *C = R->crts + np - 1;
    ulong N = C->coeff_len;
    const ulong *Mprod = crt_data_prod_primes(C);

    int map_a = 0, map_b = 0, map_q = 0; size_t mb_a = 0, mb_b = 0, mb_q = 0;
    size_t sz_ab = stride * sizeof(double);
    size_t sz_q  = zlen * sizeof(uint32_t);
    double *abuf = (double *)pbp_alloc(sz_ab, &map_a, &mb_a);
    double *bbuf = (double *)pbp_alloc(sz_ab, &map_b, &mb_b);
    uint32_t *qsum = (uint32_t *)pbp_alloc(sz_q, &map_q, &mb_q);
    if (!map_q) memset(qsum, 0, sz_q);
    if (scr_out) *scr_out = 2 * sz_ab + sz_q;

    memset(z, 0, zn * sizeof(ulong));
    ulong ztail[PBP_OVH];
    memset(ztail, 0, sizeof ztail);

    thread_pool_handle *handles = NULL;
    slong want = (max_threads > 1) ? (slong)max_threads - 1 : 0;
    if (want > 63) want = 63;
    slong nhandles = want > 0 ? flint_request_threads(&handles, want) : 0;
    ulong nth = (ulong)(1 + nhandles);

    /* Partition [0, zlen) across nth threads on multiples of 16 (exact limb boundaries since bits % 4 == 0). */
    ulong end_easy = (zn > N + 2) ? (((zn - N - 2) * 64 / bits) & ~(ulong)15) : 0;
    if (end_easy > zlen) end_easy = zlen & ~(ulong)15;
    ulong nt_acc = (end_easy >= 1024 * nth) ? nth : (end_easy >= 1024 ? end_easy / 1024 : 1);
    if (nt_acc > nth) nt_acc = nth;
    if (nt_acc > 64) nt_acc = 64;
    if (nt_acc < 1) nt_acc = 1;
    slong nh_acc = (slong)nt_acc - 1;

    ulong i_b[65], w_b[65];
    i_b[0] = 0; w_b[0] = 0;
    for (ulong t = 1; t < nt_acc; t++) {
        ulong ib = ((t * end_easy) / nt_acc) & ~(ulong)15;
        if (ib < i_b[t - 1]) ib = i_b[t - 1];
        i_b[t] = ib;
        w_b[t] = (ib * bits) >> 6;
    }
    i_b[nt_acc] = zlen;
    w_b[nt_acc] = zn;

    pbp_acc_job_t acc_jobs[64];
    pbp_sub_job_t sub_jobs[64];
    pbp_pw_job_t  pw_jobs[64];
    double *zeta = NULL, *zinv = NULL;
    ulong *zeta_u = NULL, *zinv_u = NULL;
    if (use_bailey) {
        zeta   = (double *)flint_aligned_alloc(64, n_round_up(Rout_row * sizeof(double), 64));
        zinv   = (double *)flint_aligned_alloc(64, n_round_up(Rout_row * sizeof(double), 64));
        zeta_u = (ulong *)flint_aligned_alloc(64, n_round_up(Rout_row * sizeof(ulong), 64));
        zinv_u = (ulong *)flint_aligned_alloc(64, n_round_up(Rout_row * sizeof(ulong), 64));
    }

    for (ulong l = 0; l < np; l++) {
        sd_fft_ctx_struct *Q = R->ffts + l;
        ulong m, cop = *crt_data_co_prime_red(C, l);
        NMOD_RED2(m, cop >> (FLINT_BITS - depth), cop << depth, Q->mod);
        m = nmod_inv(m, Q->mod);
        double scale = vec1d_reduce_0n_to_pmhn((slong)m, Q->p);

        if (use_bailey) {
            sd_fft_ctx_fit_depth(Q, n_max(l1, l2));
            ulong w = nmod_pow_ui(Q->primitive_root, (Q->mod.n - 1) >> depth, Q->mod);
            ulong winv = nmod_inv(w, Q->mod);
            for (ulong s = 0; s < Rout_row; s++) {
                ulong e = pbp_brev(pbp_tidx(l1, s), l1);
                ulong zu = nmod_pow_ui(w, e, Q->mod);
                ulong ziu = nmod_pow_ui(winv, e, Q->mod);
                zeta_u[s] = zu;  zeta[s] = pbp_tod(zu, Q->p);
                zinv_u[s] = ziu; zinv[s] = pbp_tod(ziu, Q->p);
            }
            pbp_to_one_prime_mt(abuf, Ra_row * C_col, a, an, bits, Q, R->slow_two_pow_tab[l], handles, nhandles);
            pbp_to_one_prime_mt(bbuf, Rb_row * C_col, b, bn, bits, Q, R->slow_two_pow_tab[l], handles, nhandles);
            pbp_bailey_col_mt(Q, abuf, zeta, zeta_u, l1, l2, Ra_row, Rout_row, 0, handles, nhandles);
            pbp_bailey_col_mt(Q, bbuf, zeta, zeta_u, l1, l2, Rb_row, Rout_row, 0, handles, nhandles);
            pbp_bailey_row_mt(Q, abuf, bbuf, l2, Rout_row, scale, handles, nhandles);
            pbp_bailey_col_mt(Q, abuf, zinv, zinv_u, l1, l2, Rout_row, Rout_row, 1, handles, nhandles);
        } else {
            sd_fft_ctx_fit_depth(Q, depth);
            pbp_to_one_prime_mt(abuf, atrunc, a, an, bits, Q, R->slow_two_pow_tab[l], handles, nhandles);
            pbp_to_one_prime_mt(bbuf, btrunc, b, bn, bits, Q, R->slow_two_pow_tab[l], handles, nhandles);
            pbp_sd_fft_trunc_mt(Q, abuf, depth, atrunc, ztrunc, handles, nhandles);
            pbp_sd_fft_trunc_mt(Q, bbuf, depth, btrunc, ztrunc, handles, nhandles);

            if (nhandles > 0 && ztrunc >= 8192) {
                ulong blk8 = ztrunc / 8;
                for (ulong t = 0; t < nth; t++) {
                    pw_jobs[t] = (pbp_pw_job_t){abuf, bbuf, Q->p, Q->pinv, scale,
                                                ((t * blk8) / nth) * 8, (((t + 1) * blk8) / nth) * 8};
                }
                for (slong i = nhandles; i > 0; i--)
                    thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_pw_worker, &pw_jobs[i]);
                pbp_pw_worker(&pw_jobs[0]);
                for (slong i = nhandles; i > 0; i--)
                    thread_pool_wait(global_thread_pool, handles[i - 1]);
            } else {
                pbp_pw_job_t j0 = {abuf, bbuf, Q->p, Q->pinv, scale, 0, ztrunc};
                pbp_pw_worker(&j0);
            }

            pbp_sd_ifft_trunc_mt(Q, abuf, depth, ztrunc, handles, nhandles);
        }

        const ulong *Ml = crt_data_co_prime(C, l);
        void (*acc_fn)(void *) = pbp_acc_tab[np - 4];
        for (ulong t = 0; t < nt_acc; t++) {
            acc_jobs[t].z = z;
            acc_jobs[t].w0 = w_b[t]; acc_jobs[t].w1 = w_b[t + 1];
            acc_jobs[t].qsum = qsum; acc_jobs[t].abuf = abuf;
            acc_jobs[t].i0 = i_b[t]; acc_jobs[t].i1 = i_b[t + 1];
            acc_jobs[t].bits = bits; acc_jobs[t].Ml = Ml; acc_jobs[t].Q = Q;
        }
        for (slong i = nh_acc; i > 0; i--)
            thread_pool_wake(global_thread_pool, handles[i - 1], 0, acc_fn, &acc_jobs[i]);
        acc_fn(&acc_jobs[0]);
        for (slong i = nh_acc; i > 0; i--)
            thread_pool_wait(global_thread_pool, handles[i - 1]);

        /* Fold overhangs into z (and ztail for the last thread) */
        for (ulong t = 0; t < nt_acc; t++) {
            ulong w = w_b[t + 1];
            unsigned char cf = 0;
            for (ulong k = 0; k < PBP_OVH; k++) {
                if (w + k < zn)
                    cf = _addcarry_ulong(cf, z[w + k], acc_jobs[t].ovh[k], &z[w + k]);
                else {
                    ulong ti = (w + k) - zn;
                    if (ti < PBP_OVH) cf = _addcarry_ulong(cf, ztail[ti], acc_jobs[t].ovh[k], &ztail[ti]);
                }
            }
            for (ulong kw = w + PBP_OVH; cf; kw++) {
                if (kw < zn) cf = (++z[kw] == 0);
                else { ulong ti = kw - zn; if (ti < PBP_OVH) cf = (++ztail[ti] == 0); else break; }
            }
        }
    }

    /* Final parallel subtraction of q_i * Mprod */
    void (*sub_fn)(void *) = pbp_sub_tab[np - 4];
    for (ulong t = 0; t < nt_acc; t++) {
        sub_jobs[t].z = z;
        sub_jobs[t].w0 = w_b[t]; sub_jobs[t].w1 = w_b[t + 1];
        sub_jobs[t].qsum = qsum;
        sub_jobs[t].i0 = i_b[t]; sub_jobs[t].i1 = i_b[t + 1];
        sub_jobs[t].bits = bits; sub_jobs[t].Mprod = Mprod;
    }
    for (slong i = nh_acc; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, sub_fn, &sub_jobs[i]);
    sub_fn(&sub_jobs[0]);
    for (slong i = nh_acc; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);

    for (ulong t = 0; t < nt_acc; t++) {
        ulong w = w_b[t + 1];
        unsigned char bw = 0;
        for (ulong k = 0; k < PBP_OVH; k++) {
            if (w + k < zn)
                bw = _subborrow_ulong(bw, z[w + k], sub_jobs[t].ovh[k], &z[w + k]);
            else {
                ulong ti = (w + k) - zn;
                if (ti < PBP_OVH) bw = _subborrow_ulong(bw, ztail[ti], sub_jobs[t].ovh[k], &ztail[ti]);
            }
        }
        for (ulong kw = w + PBP_OVH; bw; kw++) {
            if (kw < zn) { ulong old = z[kw]; z[kw] = old - 1; bw = (old == 0); }
            else { ulong ti = kw - zn; if (ti < PBP_OVH) { ulong old = ztail[ti]; ztail[ti] = old - 1; bw = (old == 0); } else break; }
        }
    }

    if (handles) flint_give_back_threads(handles, nhandles);
    if (zeta) flint_aligned_free(zeta);
    if (zinv) flint_aligned_free(zinv);
    if (zeta_u) flint_aligned_free(zeta_u);
    if (zinv_u) flint_aligned_free(zinv_u);
    pbp_free(qsum, map_q, mb_q);
    pbp_free(bbuf, map_b, mb_b);
    pbp_free(abuf, map_a, mb_a);
    return 1;
}

int hp_pbp_mul(unsigned long *z, const unsigned long *a, unsigned long an,
               const unsigned long *b, unsigned long bn, int max_threads)
{
    return hp_pbp_mul_ex(z, a, an, b, bn, max_threads, NULL);
}

#endif /* HP_PBP_C */
