#ifndef HP_RFFT_H
#define HP_RFFT_H
#include <stddef.h>
#include <stdint.h>

typedef struct hp_rfft_s hp_rfft_t;

/* Precompute a real-to-complex float64 FFT of b[0..bn) for multiplying inputs of up to an_max limbs.
 * Uses balanced signed base-2^b digits (b=21 for an_max<=350, b=20 for an_max<=1400, b=19 for <=3000),
 * mathematically exact in IEEE-754 double precision. Returns NULL if FFTW is disabled or an_max > 3000. */
hp_rfft_t *hp_rfft_init(const unsigned long *b, size_t bn, size_t an_max);

/* Multiply z[0..an+bn) = a[0..an) * b using precomputed RFFT M (thread-safe, uses TLS scratch). */
void hp_rfft_mul(unsigned long *z, const unsigned long *a, size_t an, const hp_rfft_t *M);

/* Free precomputed RFFT object. */
void hp_rfft_clear(hp_rfft_t *M);

/* Max supported a-length (in limbs) for precomputed RFFT M. */
size_t hp_rfft_anmax(const hp_rfft_t *M);

/* Release calling thread's TLS scratch buffers. */
void hp_rfft_release_tls(void);

#endif
