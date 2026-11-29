/* Parallel single-prime forward truncated FFT using FLINT 3.4.0's sd_fft internals.
 * Compiled as its own TU to avoid macro collisions with sd_ifft.c / hp_mul.c. */
#define sd_fft_trunc pbp_sd_fft_trunc_seq
#include "fft_small/sd_fft.c"
#undef sd_fft_trunc

#include "thread_pool.h"
#include "thread_support.h"

typedef struct {
    const sd_fft_ctx_struct *Q;
    double *d;
    ulong k1, k2, l2, z1, z2, z2p, n1, n1p, n2;
    ulong a0, a1;
    int phase; /* 0 = columns, 1 = rows */
} pbp_fft_job_t;

static void pbp_fft_worker(void *v)
{
    pbp_fft_job_t *J = (pbp_fft_job_t *)v;
    const sd_fft_ctx_struct *Q = J->Q;
    double *d = J->d;
    ulong k1 = J->k1, k2 = J->k2, l2 = J->l2;
    if (J->phase == 0) {
        ulong z1 = J->z1, z2 = J->z2, n1p = J->n1p;
        ulong S = (ulong)1 << k2;
        for (ulong a = J->a0; a < J->a1; a++)
            sd_fft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < z2), n1p);
    } else {
        ulong n1 = J->n1, n2 = J->n2, z2p = J->z2p;
        for (ulong b = J->a0; b < J->a1; b++) {
            ulong otrunc = (b < n1) ? l2 : n2;
            sd_fft_trunc_internal(Q, d + BLK_SZ * (b << k2), 1, k2, b, z2p, otrunc);
        }
    }
}

void pbp_sd_fft_trunc_mt(sd_fft_ctx_t Q, double *d, ulong L, ulong itrunc, ulong otrunc,
                         thread_pool_handle *handles, slong nhandles)
{
    FLINT_ASSERT(itrunc <= n_pow2(L));
    FLINT_ASSERT(otrunc <= n_pow2(L));
    if (nhandles <= 0 || L <= LG_BLK_SZ + 4) {
        pbp_sd_fft_trunc_seq(Q, d, L, itrunc, otrunc);
        return;
    }
    sd_fft_ctx_fit_depth(Q, L);
    ulong new_itrunc = n_cdiv(itrunc, BLK_SZ);
    ulong new_otrunc = n_cdiv(otrunc, BLK_SZ);
    for (int i = 0; i < ((-(int)itrunc) & (BLK_SZ - 1)); i++)
        d[itrunc + i] = 0.0;

    ulong k = L - LG_BLK_SZ;
    ulong k1 = k / 2, k2 = k - k1;
    ulong l2 = n_pow2(k2);
    ulong n1 = new_otrunc >> k2, n2 = new_otrunc & (l2 - 1);
    ulong z1 = new_itrunc >> k2, z2 = new_itrunc & (l2 - 1);
    ulong n1p = n1 + (n2 != 0);
    ulong z2p = n_min(l2, new_itrunc);

    ulong nth = (ulong)(nhandles + 1);
    pbp_fft_job_t jobs[64];
    if (nth > 64) { nth = 64; nhandles = 63; }

    /* Phase 1: columns [0, z2p) */
    for (ulong t = 0; t < nth; t++) {
        jobs[t] = (pbp_fft_job_t){Q, d, k1, k2, l2, z1, z2, z2p, n1, n1p, n2,
                                  (t * z2p) / nth, ((t + 1) * z2p) / nth, 0};
    }
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_fft_worker, &jobs[i]);
    pbp_fft_worker(&jobs[0]);
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);

    /* Phase 2: rows [0, n1p) */
    for (ulong t = 0; t < nth; t++) {
        jobs[t].phase = 1;
        jobs[t].a0 = (t * n1p) / nth;
        jobs[t].a1 = ((t + 1) * n1p) / nth;
    }
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_fft_worker, &jobs[i]);
    pbp_fft_worker(&jobs[0]);
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);
}

#ifdef _OPENMP
#include <omp.h>
void pbp_sd_fft_trunc_omp(sd_fft_ctx_t Q, double *d, ulong L, ulong itrunc, ulong otrunc, int nth)
{
    FLINT_ASSERT(itrunc <= n_pow2(L));
    FLINT_ASSERT(otrunc <= n_pow2(L));
    if (nth <= 1 || L <= LG_BLK_SZ + 4) {
        pbp_sd_fft_trunc_seq(Q, d, L, itrunc, otrunc);
        return;
    }
    sd_fft_ctx_fit_depth(Q, L);
    ulong new_itrunc = n_cdiv(itrunc, BLK_SZ);
    ulong new_otrunc = n_cdiv(otrunc, BLK_SZ);
    for (int i = 0; i < ((-(int)itrunc) & (BLK_SZ - 1)); i++)
        d[itrunc + i] = 0.0;

    ulong k = L - LG_BLK_SZ;
    ulong k1 = k / 2, k2 = k - k1;
    ulong l2 = n_pow2(k2);
    ulong n1 = new_otrunc >> k2, n2 = new_otrunc & (l2 - 1);
    ulong z1 = new_itrunc >> k2, z2 = new_itrunc & (l2 - 1);
    ulong n1p = n1 + (n2 != 0);
    ulong z2p = n_min(l2, new_itrunc);
    ulong S = (ulong)1 << k2;

    #pragma omp parallel num_threads(nth)
    {
        #pragma omp for schedule(static)
        for (ulong a = 0; a < z2p; a++)
            sd_fft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < z2), n1p);
        #pragma omp for schedule(static)
        for (ulong b = 0; b < n1p; b++)
            sd_fft_trunc_internal(Q, d + BLK_SZ * (b << k2), 1, k2, b, z2p, (b < n1) ? l2 : n2);
    }
}
#endif
