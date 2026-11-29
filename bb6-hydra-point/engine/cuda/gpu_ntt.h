/* cuda/gpu_ntt.h: Shared C ABI for 3-prime 64-bit Goldilocks/Solinas CUDA NTT big-int multiplier.
 *
 * Exact integer multiplication for Hydra Point (an, bn up to ~10^9 limbs; L up to 2^34).
 * Uses 3 x 64-bit NTT-friendly primes (p0*p1*p2 > 2^190 > 2^34 * (2^64-1)^2) so raw uint64_t
 * GMP limbs require ZERO bit-repacking and Garner CRT is 100% exact (no floating-point rounding).
 *
 * All functions are thread-safe and return 1 on success / 0 on fallback-to-CPU (except init/counts).
 */
#ifndef GPU_NTT_H
#define GPU_NTT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gpu_precomp_s gpu_precomp_t;

/* Lifecycle & telemetry */
int    gpu_ntt_init(int device_id);          /* 0 on success, <0 if unavailable; idempotent */
void   gpu_ntt_shutdown(void);
size_t gpu_ntt_vram_free(void);              /* bytes of free VRAM (0 if not initialized) */
size_t gpu_ntt_vram_total(void);
void   gpu_ntt_stats(unsigned long *nmul, unsigned long *npre,
                     double *t_total_s, double *t_h2d_s, double *t_kern_s, double *t_d2h_s);
void   gpu_ntt_reset_stats(void);

/* Prime metadata (3 x 64-bit NTT primes, each with 2^32 | (p_i - 1) or higher) */
int      gpu_ntt_prime_count(void);          /* returns 3 */
uint64_t gpu_ntt_prime(int pi);              /* pi in {0, 1, 2} */

/* Exact uncached big-int multiply: z[0..an+bn) = a[0..an) * b[0..bn).
 * Returns 1 on success, 0 if unsupported/OOM (caller falls back to CPU). */
int gpu_ntt_mul(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn);

/* Precomputed cached-transform API (for powers 3^(64K)):
 * keep_on_gpu: 1 = keep 3-prime NTT in VRAM if space permits; 0 = keep in pinned host RAM. */
gpu_precomp_t *gpu_precomp_init(const uint64_t *b, size_t bn, size_t an_max, int keep_on_gpu);
void           gpu_precomp_free(gpu_precomp_t *pre);
size_t         gpu_precomp_bytes(const gpu_precomp_t *pre);
int            gpu_precomp_in_vram(const gpu_precomp_t *pre);
size_t         gpu_precomp_bn(const gpu_precomp_t *pre);

/* Exact cached-transform multiply: z[0..an+pre->bn) = a[0..an) * b[0..pre->bn). */
int gpu_mul_precomp(uint64_t *z, const uint64_t *a, size_t an, const gpu_precomp_t *pre);

/* Exact fused sum + cached-transform multiply for -SM 1 workers:
 * computes z = (sum_{i=0}^{ns-1} sp[i][0..sl[i])) * b.
 * Output length written to *zn_out (at most max_sl + 1 + pre->bn). */
int gpu_mul_precomp_sum(uint64_t *z, size_t *zn_out,
                        const uint64_t *const *sp, const size_t *sl, int ns,
                        const gpu_precomp_t *pre);

/* 4-step Bailey single-prime primitives for out-of-core disk multiplies (ooc_pbp.c).
 * Matrix is R x C with R = 2^l1, C = 2^l2, row-major, valid rows [0..Rx) -> [0..Rout).
 * All buffers are raw uint64_t residues mod p_pi. */
int gpu_bailey_fwd(uint64_t *h_buf, size_t l1, size_t l2, size_t Rx, size_t Rout, int pi);
int gpu_bailey_mul_inv(uint64_t *h_a, const uint64_t *h_bhat,
                       size_t l1, size_t l2, size_t Rout, int pi);

/* Exact 3-prime Garner CRT + parallel carry propagation:
 * Given residues r0[i] mod p0, r1[i] mod p1, r2[i] mod p2 for i in [0..len),
 * reconstructs exact 192-bit convolution coefficients and propagates carries into z[0..zn). */
int gpu_crt3_carry(uint64_t *h_z, size_t zn,
                   const uint64_t *r0, const uint64_t *r1, const uint64_t *r2, size_t len);

/* Pinned host memory helpers (faster H2D/D2H DMA for engine buffers) */
void *gpu_pinned_alloc(size_t bytes);
void  gpu_pinned_free(void *p);

#ifdef __cplusplus
}
#endif

#endif /* GPU_NTT_H */
