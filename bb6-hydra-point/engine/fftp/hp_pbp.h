#ifndef HP_PBP_H
#define HP_PBP_H
#include <stddef.h>
#include <stdint.h>

/* Prime-by-Prime Online-CRT parallel integer multiply: z[0..an+bn) = a[0..an) * b[0..bn).
 * Uses ~1.0x output bytes of scratch (vs FLINT's ~11.4x) and parallelizes each single prime
 * across the caller's FLINT thread pool workers (up to max_threads).
 * Returns 1 on success, 0 if inputs are too small/large for fft_small profiles (caller falls back to flint_mpn_mul). */
int hp_pbp_mul(unsigned long *z, const unsigned long *a, unsigned long an,
               const unsigned long *b, unsigned long bn, int max_threads);

/* Same, also reporting peak scratch bytes allocated (for benchmarking/diagnostics). */
int hp_pbp_mul_ex(unsigned long *z, const unsigned long *a, unsigned long an,
                  const unsigned long *b, unsigned long bn, int max_threads, size_t *scr_out);
#endif
