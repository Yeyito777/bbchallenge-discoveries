/* Parallel single-prime inverse truncated FFT using FLINT 3.4.0's sd_ifft internals.
 * Compiled as its own TU to avoid macro collisions with sd_fft.c / hp_mul.c. */
#define sd_ifft_trunc pbp_sd_ifft_trunc_seq
#include "fft_small/sd_ifft.c"
#undef sd_ifft_trunc

#include "thread_pool.h"
#include "thread_support.h"

typedef struct {
    const sd_fft_ctx_struct *Q;
    double *d;
    ulong k1, k2, z1, n1, m, mp;
    int fp;
    ulong a0, a1;
    int phase; /* 0 = complete rows, 1 = rightmost cols, 2 = leftmost cols */
} pbp_ifft_job_t;

static void pbp_ifft_worker(void *v)
{
    pbp_ifft_job_t *J = (pbp_ifft_job_t *)v;
    const sd_fft_ctx_struct *Q = J->Q;
    double *d = J->d;
    ulong k1 = J->k1, k2 = J->k2, S = (ulong)1 << k2;
    if (J->phase == 0) {
        for (ulong b = J->a0; b < J->a1; b++)
            sd_ifft_no_trunc_internal(Q, d + BLK_SZ * (b << k2), 1, k2, b);
    } else if (J->phase == 1) {
        ulong z1 = J->z1, mp = J->mp, n1 = J->n1; int fp = J->fp;
        for (ulong a = J->a0; a < J->a1; a++)
            sd_ifft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < mp), n1, fp);
    } else {
        ulong z1 = J->z1, m = J->m, n1 = J->n1;
        for (ulong a = J->a0; a < J->a1; a++)
            sd_ifft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < m), n1 + 1, 0);
    }
}

static void pbp_ifft_run(pbp_ifft_job_t *jobs, ulong lo, ulong hi, int phase,
                         thread_pool_handle *handles, slong nhandles)
{
    if (hi <= lo) return;
    ulong nth = (ulong)(nhandles + 1), len = hi - lo;
    if (len < nth) { nth = len; nhandles = (slong)nth - 1; }
    for (ulong t = 0; t < nth; t++) {
        jobs[t].phase = phase;
        jobs[t].a0 = lo + (t * len) / nth;
        jobs[t].a1 = lo + ((t + 1) * len) / nth;
    }
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wake(global_thread_pool, handles[i - 1], 0, pbp_ifft_worker, &jobs[i]);
    pbp_ifft_worker(&jobs[0]);
    for (slong i = nhandles; i > 0; i--)
        thread_pool_wait(global_thread_pool, handles[i - 1]);
}

void pbp_sd_ifft_trunc_mt(sd_fft_ctx_t Q, double *d, ulong L, ulong trunc,
                          thread_pool_handle *handles, slong nhandles)
{
    FLINT_ASSERT(trunc <= n_pow2(L));
    if (nhandles <= 0 || L <= LG_BLK_SZ + 4) {
        pbp_sd_ifft_trunc_seq(Q, d, L, trunc);
        return;
    }
    sd_fft_ctx_fit_depth(Q, L);
    ulong new_trunc = n_cdiv(trunc, BLK_SZ);
    ulong k = L - LG_BLK_SZ;
    ulong k1 = k / 2, k2 = k - k1;
    ulong l2 = n_pow2(k2);
    ulong n = new_trunc, z = new_trunc;
    ulong n1 = n >> k2, n2 = n & (l2 - 1);
    ulong z1 = z >> k2, z2 = z & (l2 - 1);
    int fp = (n2 > 0);
    ulong z2p = n_min(l2, z);
    ulong m = n_min(n2, z2);
    ulong mp = n_max(n2, z2);

    if (nhandles > 63) nhandles = 63;
    pbp_ifft_job_t jobs[64];
    for (slong t = 0; t <= nhandles; t++)
        jobs[t] = (pbp_ifft_job_t){Q, d, k1, k2, z1, n1, m, mp, fp, 0, 0, 0};

    /* 1. complete rows [0, n1) */
    pbp_ifft_run(jobs, 0, n1, 0, handles, nhandles);
    /* 2. rightmost columns [n2, z2p) */
    pbp_ifft_run(jobs, n2, z2p, 1, handles, nhandles);
    /* 3. last partial row (if fp) */
    if (fp)
        sd_ifft_trunc_internal(Q, d + BLK_SZ * (n1 << k2), 1, k2, n1, z2p, n2, 0);
    /* 4. leftmost columns [0, n2) */
    pbp_ifft_run(jobs, 0, n2, 2, handles, nhandles);
}

#ifdef _OPENMP
#include <omp.h>
void pbp_sd_ifft_trunc_omp(sd_fft_ctx_t Q, double *d, ulong L, ulong trunc, int nth)
{
    FLINT_ASSERT(trunc <= n_pow2(L));
    if (nth <= 1 || L <= LG_BLK_SZ + 4) {
        pbp_sd_ifft_trunc_seq(Q, d, L, trunc);
        return;
    }
    sd_fft_ctx_fit_depth(Q, L);
    ulong new_trunc = n_cdiv(trunc, BLK_SZ);
    ulong k = L - LG_BLK_SZ;
    ulong k1 = k / 2, k2 = k - k1;
    ulong l2 = n_pow2(k2);
    ulong n = new_trunc, z = new_trunc;
    ulong n1 = n >> k2, n2 = n & (l2 - 1);
    ulong z1 = z >> k2, z2 = z & (l2 - 1);
    int fp = (n2 > 0);
    ulong z2p = n_min(l2, z);
    ulong m = n_min(n2, z2);
    ulong mp = n_max(n2, z2);
    ulong S = (ulong)1 << k2;

    #pragma omp parallel num_threads(nth)
    {
        #pragma omp for schedule(static)
        for (ulong b = 0; b < n1; b++)
            sd_ifft_no_trunc_internal(Q, d + BLK_SZ * (b << k2), 1, k2, b);
        #pragma omp for schedule(static)
        for (ulong a = n2; a < z2p; a++)
            sd_ifft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < mp), n1, fp);
        #pragma omp single
        if (fp)
            sd_ifft_trunc_internal(Q, d + BLK_SZ * (n1 << k2), 1, k2, n1, z2p, n2, 0);
        #pragma omp for schedule(static)
        for (ulong a = 0; a < n2; a++)
            sd_ifft_trunc_block(Q, d + BLK_SZ * a, S, k1, 0, z1 + (a < m), n1 + 1, 0);
    }
}
#endif
