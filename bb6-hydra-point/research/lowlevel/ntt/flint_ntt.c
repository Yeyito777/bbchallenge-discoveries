// FLINT fft_small single-prime forward+inverse truncated FFT timing (C, since fft_small.h uses C11 atomics)
#include <flint/flint.h>
#include <flint/fft_small.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
double flint_ntt_time(int L, unsigned long trunc) {        // seconds per fwd+inv at depth L, truncation trunc points
  sd_fft_ctx_t Q; sd_fft_ctx_init_prime(Q, UWORD(0x0003f00000000001));
  sd_fft_ctx_fit_depth(Q, L);
  double *d = (double *)flint_aligned_alloc(4096, sd_fft_ctx_data_size(L) * sizeof(double));
  for (ulong i = 0; i < sd_fft_ctx_data_size(L); i++) d[i] = (double)(i % 1000);
  double t0 = now(); long reps = 0;
  do { sd_fft_trunc(Q, d, L, trunc, trunc); sd_ifft_trunc(Q, d, L, trunc); reps++; } while (now() - t0 < 0.3);
  double t = (now() - t0) / reps;
  flint_aligned_free(d); sd_fft_ctx_clear(Q);
  return t;
}
