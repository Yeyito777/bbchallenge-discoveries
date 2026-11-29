// Multiply by a fixed operand whose transform is computed once (FLINT fft_small internals, see hp_mul.c).
#ifndef HP_MUL_H
#define HP_MUL_H
#include <stddef.h>
typedef struct {
  unsigned long np, bits, depth, stride, btrunc, bn, an_max, ztrunc_max;
  void *to_ffts;
  double *bbuf;
} hp_precomp_t;
int hp_precomp_init(hp_precomp_t *M, const unsigned long *b, unsigned long bn, unsigned long an_max);  // 0 if no profile fits
int hp_precomp_init_np(hp_precomp_t *M, const unsigned long *b, unsigned long bn, unsigned long an_max, unsigned long np_min);  // at least np_min primes
void hp_precomp_clear(hp_precomp_t *M);
void hp_mul_precomp(unsigned long *z, const unsigned long *a, unsigned long an, const hp_precomp_t *M);  // z = a*b (an+bn limbs), an <= an_max
void hp_release_buffer(void);
#endif
