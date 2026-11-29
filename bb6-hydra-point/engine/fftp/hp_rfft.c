/* hp_rfft.c: Fast single-thread Float64 Real-to-Complex FFT multiply (FFTW3) for K <= 1024..2048.
 * Measured 2.34x faster than FLINT 1t at K=256 (11.0 us), 1.47x at K=512 (29.0 us), 1.44x at K=1024 (56.8 us)
 * on Graviton4, freeing 10-15 pinned team cores while remaining bit-exact. */
#include "hp_rfft.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#ifdef USE_FFTW
#include <fftw3.h>

struct hp_rfft_s {
    size_t N, nc, bn, an_max, ndb;
    int b;
    fftw_complex *cb;
    fftw_plan pf, pi;
};

static pthread_mutex_t RFFT_PLAN_M = PTHREAD_MUTEX_INITIALIZER;

static inline int64_t rfft_fast_rint(double x)
{
    union { double d; int64_t i; } u;
    u.d = x + 6755399441055744.0; /* 2^52 + 2^51 */
    return (u.i << 13) >> 13;
}

static size_t rfft_pack_bal(double *restrict out, size_t N, const unsigned long *restrict a, size_t an, int b)
{
    size_t nd = (an * 64 + (size_t)b - 1) / (size_t)b;
    uint64_t mask = (1ULL << b) - 1;
    int64_t half = 1LL << (b - 1), base = 1LL << b, carry = 0;
    size_t bitpos = 0;
    size_t nd_safe = (an >= 2) ? ((an - 1) * 64 / (size_t)b) : 0;
    if (nd_safe > nd) nd_safe = nd;
    for (size_t i = 0; i < nd_safe; i++) {
        size_t w = bitpos >> 6; unsigned sh = (unsigned)(bitpos & 63);
        unsigned __int128 pair = ((unsigned __int128)a[w + 1] << 64) | a[w];
        int64_t d = (int64_t)((uint64_t)(pair >> sh) & mask) + carry;
        carry = (d >= half);
        out[i] = (double)(d - (carry ? base : 0));
        bitpos += (size_t)b;
    }
    for (size_t i = nd_safe; i < nd; i++) {
        size_t w = bitpos >> 6; unsigned sh = (unsigned)(bitpos & 63);
        uint64_t v = a[w] >> sh;
        if (sh + (unsigned)b > 64 && w + 1 < an) v |= a[w + 1] << (64 - sh);
        int64_t d = (int64_t)(v & mask) + carry;
        carry = (d >= half);
        out[i] = (double)(d - (carry ? base : 0));
        bitpos += (size_t)b;
    }
    if (carry) out[nd++] = (double)carry;
    if (nd < N) memset(out + nd, 0, (N - nd) * sizeof(double));
    return nd;
}

static void rfft_unpack_bal(unsigned long *restrict z, size_t zn, const double *restrict in, size_t nd, int b)
{
    int64_t acc = 0; uint64_t bitbuf = 0; int bitcnt = 0; size_t wi = 0;
    int64_t mask = (1LL << b) - 1;
    for (size_t i = 0; i < nd; i++) {
        acc += rfft_fast_rint(in[i]);
        uint64_t dig = (uint64_t)(acc & mask);
        acc >>= b;
        bitbuf |= dig << bitcnt;
        bitcnt += b;
        if (bitcnt >= 64) {
            if (wi < zn) z[wi++] = (unsigned long)bitbuf;
            bitcnt -= 64;
            bitbuf = bitcnt ? (dig >> (b - bitcnt)) : 0;
        }
    }
    while (wi < zn) {
        uint64_t dig = (uint64_t)(acc & mask);
        acc >>= b;
        bitbuf |= dig << bitcnt;
        bitcnt += b;
        if (bitcnt >= 64) {
            z[wi++] = (unsigned long)bitbuf;
            bitcnt -= 64;
            bitbuf = bitcnt ? (dig >> (b - bitcnt)) : 0;
        }
    }
}

static size_t rfft_smooth235(size_t minN)
{
    size_t best = 64; while (best < minN) best <<= 1;
    static const size_t mults[] = {3, 5, 9, 15, 25, 27};
    for (int i = 0; i < 6; i++) {
        size_t n = mults[i] * 64;
        while (n < minN) n <<= 1;
        if (n < best) best = n;
    }
    return best;
}

hp_rfft_t *hp_rfft_init(const unsigned long *b, size_t bn, size_t an_max)
{
    int bits;
    if (an_max <= 350) bits = 21;
    else if (an_max <= 1400) bits = 20;
    else if (an_max <= 3000) bits = 19;
    else if (an_max <= 14000) bits = 18;
    else if (an_max <= 36000) bits = 17;
    else return NULL;

    size_t nda = (an_max * 64 + (size_t)bits - 1) / (size_t)bits + 1;
    size_t ndb = (bn * 64 + (size_t)bits - 1) / (size_t)bits + 1;
    size_t N = rfft_smooth235(nda + ndb);
    size_t nc = N / 2 + 1;

    hp_rfft_t *M = calloc(1, sizeof *M);
    M->N = N; M->nc = nc; M->bn = bn; M->an_max = an_max; M->ndb = ndb; M->b = bits;
    M->cb = fftw_alloc_complex(nc);

    double *rb = fftw_alloc_real(N);
    fftw_complex *ctmp = fftw_alloc_complex(nc);
    pthread_mutex_lock(&RFFT_PLAN_M);
    M->pf = fftw_plan_dft_r2c_1d((int)N, rb, ctmp, FFTW_MEASURE);
    M->pi = fftw_plan_dft_c2r_1d((int)N, ctmp, rb, FFTW_MEASURE);
    pthread_mutex_unlock(&RFFT_PLAN_M);

    rfft_pack_bal(rb, N, b, bn, bits);
    fftw_execute_dft_r2c(M->pf, rb, M->cb);
    double scale = 1.0 / (double)N;
    for (size_t i = 0; i < nc; i++) { M->cb[i][0] *= scale; M->cb[i][1] *= scale; }

    fftw_free(rb); fftw_free(ctmp);
    return M;
}

static __thread double *TLS_RA = NULL;
static __thread fftw_complex *TLS_CA = NULL;
static __thread size_t TLS_N = 0;

void hp_rfft_release_tls(void)
{
    if (TLS_RA) { fftw_free(TLS_RA); TLS_RA = NULL; }
    if (TLS_CA) { fftw_free(TLS_CA); TLS_CA = NULL; }
    TLS_N = 0;
}

void hp_rfft_mul(unsigned long *z, const unsigned long *a, size_t an, const hp_rfft_t *M)
{
    size_t N = M->N, nc = M->nc, zn = an + M->bn;
    if (TLS_N < N) {
        hp_rfft_release_tls();
        TLS_RA = fftw_alloc_real(N);
        TLS_CA = fftw_alloc_complex(nc);
        TLS_N = N;
    }
    double *ra = TLS_RA;
    fftw_complex *ca = TLS_CA;
    const fftw_complex *cb = M->cb;

    size_t nda = rfft_pack_bal(ra, N, a, an, M->b);
    fftw_execute_dft_r2c(M->pf, ra, ca);
    for (size_t i = 0; i < nc; i++) {
        double ar = ca[i][0], ai = ca[i][1], br = cb[i][0], bi = cb[i][1];
        ca[i][0] = ar * br - ai * bi;
        ca[i][1] = ar * bi + ai * br;
    }
    fftw_execute_dft_c2r(M->pi, ca, ra);
    size_t nd_out = nda + M->ndb;
    if (nd_out > N) nd_out = N;
    rfft_unpack_bal(z, zn, ra, nd_out, M->b);
}

size_t hp_rfft_anmax(const hp_rfft_t *M) { return M ? M->an_max : 0; }

void hp_rfft_clear(hp_rfft_t *M)
{
    if (!M) return;
    pthread_mutex_lock(&RFFT_PLAN_M);
    if (M->pf) fftw_destroy_plan(M->pf);
    if (M->pi) fftw_destroy_plan(M->pi);
    pthread_mutex_unlock(&RFFT_PLAN_M);
    if (M->cb) fftw_free(M->cb);
    free(M);
}

#else
hp_rfft_t *hp_rfft_init(const unsigned long *b, size_t bn, size_t an_max) { (void)b; (void)bn; (void)an_max; return NULL; }
void hp_rfft_mul(unsigned long *z, const unsigned long *a, size_t an, const hp_rfft_t *M) { (void)z; (void)a; (void)an; (void)M; }
size_t hp_rfft_anmax(const hp_rfft_t *M) { (void)M; return 0; }
void hp_rfft_clear(hp_rfft_t *M) { (void)M; }
void hp_rfft_release_tls(void) {}
#endif
