/* cuda/gpu_ntt.cu: 3-prime 64-bit NTT big-integer multiplier on CUDA (the gpu_ntt.h ABI).
 *
 * Transforms. A length-2^n NTT is a chain of in-place shared-memory passes. Forward = DIF (natural in, bit-reversed
 * out); inverse = DIT (bit-reversed in, natural out), so a convolution never permutes. A pass of radix 2^r on a
 * sub-problem of length Lcur = 2^r * S splits index i = i1*S + t; it does the 2^r-point DFT over i1 for every t in
 * shared memory (rounds of radix-8 register butterflies) and multiplies output k1 by w_Lcur^(t*k1) (the 4-step
 * twiddle), leaving S-point sub-problems in contiguous blocks. Strided tiles are 2^r rows x W columns (2048 words
 * while W >= 8, else 4096), read and written as W-word rows. The last pass of a contiguous transform takes whole
 * 2^r-point groups (r <= 11, 2048-word tiles): n = 27 is 8 + 8 + 11. A column transform (Bailey layout, stride ld)
 * uses only W-column passes. Twiddles w^e come from two tables of 2^(n/2) entries: w^e = T_lo[e mod 2^h] T_hi[e >> h].
 *
 * Products. Per prime: b is reduced inside its first pass (scaled by 1/L) and transformed; a likewise, and its
 * last forward pass, the pointwise product and the first inverse pass are one kernel. The smaller operand is copied
 * first and transformed for all three primes while the larger one is copied (second stream). Then a 192-bit
 * Garner CRT fused with carry propagation: blocks of 1024 limbs in chunks of 16 accumulate the coefficients
 * serially, a chunk hands its <= 129-bit overflow to the next (in shared memory within a block), and the remaining
 * 1-bit carries are resolved by a generate/propagate scan. All exact (all-ones limbs included).
 *
 * Device memory per call (words; L = 2^ceil(log2(an+bn-1)), zn = an+bn): gpu_ntt_mul an + bn + 2L + 2.3zn (4L
 * with the copy overlap, used when it fits); gpu_mul_precomp an + L + 2.3zn beside the 3L-word cached transform
 * (or + L more when the transform is in pinned host memory). Calls that do not fit return 0 (CPU fallback).
 * A10G (23 GB): products up to 2^28 x 2^28 limbs.
 *
 * Bailey primitives (out-of-core disk products): the layout contract of the engine's CPU reference (gnref_* in
 * engine-gpu-bridge/cuda/gpu_ntt_stub.c): column DIF truncated to the first Rout bit-reversed rows, twist
 * w_N^(brev_l1(s) m), row DIF; the inverse uses an in-place truncated inverse FFT on the columns. Buffers larger
 * than VRAM go through in column / row chunks (cudaMemcpy2D), as does gpu_crt3_carry (ranges with carry hand-off).
 *
 * Threads: one mutex serializes all GPU work (one large product saturates the GPU); device workspace is cached
 * across calls and dropped when an allocation needs the room. GPU_NTT_BUDGET_MB=m caps the device budget (tests).
 *
 * Linking (static library, C ABI): libgpuntt.a needs -lcudart (or -lcudart_static -ldl -lrt -lpthread) and
 * -lstdc++, e.g. -L/usr/local/cuda/lib64 -lcudart -lstdc++. Engine buffers passed to the API may be pageable;
 * gpu_pinned_alloc'ed ones copy about 10% faster.
 *
 * A10G (bench_ntt bench): an = bn = 2^26 limbs in 268 ms pinned / 294 ms pageable (h2d 80, compute 108, d2h 81),
 * 2^22 in 16 ms; FLINT flint_mpn_mul on one core of the host EPYC 7R32 is about 44x / 40x slower. */
#include <cuda_runtime.h>
#include <cub/cub.cuh>
#include <mutex>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "gpu_arith.cuh"
#include "gpu_ntt.h"

using namespace gn;
typedef unsigned __int128 u128;

/* ------------------------------------------------------------------------------------------------ host math */
static const uint64_t HP[3] = {GN_P(GN_K0), GN_P(GN_K1), GN_P(GN_K2)};
static const unsigned HV2[3] = {42, 46, 46};
static uint64_t hmul(uint64_t a, uint64_t b, uint64_t p) { return (uint64_t)((u128)a * b % p); }
static uint64_t hpow(uint64_t a, uint64_t e, uint64_t p) {
  uint64_t r = 1; a %= p;
  while (e) { if (e & 1) r = hmul(r, a, p); a = hmul(a, a, p); e >>= 1; }
  return r;
}
static uint64_t hinv(uint64_t a, uint64_t p) { return hpow(a, p - 2, p); }
static uint64_t hmont(uint64_t x, uint64_t p) { return (uint64_t)(((u128)(x % p) << 64) % p); } /* x R mod p */
static uint64_t hroot(int pi, unsigned n) {                     /* w_{2^n} by the shared convention */
  uint64_t p = HP[pi], x = 2;
  while (hpow(x, (p - 1) / 2, p) != p - 1) x++;
  return hpow(x, (p - 1) >> n, p);
}
static unsigned clog2(uint64_t x) { unsigned l = 0; while (((uint64_t)1 << l) < x) l++; return l; }

/* ------------------------------------------------------------------------------------------------ device kernels */
#define TILE 4096u             /* words per tile of a strided pass (r <= 12) */
#define TILE_C 2048u           /* words per tile of a contiguous pass (r <= 11): more blocks per SM */
#define RC 11u
#define NT 256u
#define CRT_BL 1024u          /* limbs per CRT block */
#define CRT_CH 16u            /* limbs per carry chunk */

__device__ __forceinline__ uint32_t pidx(uint32_t i) { return i + (i >> 4); }
__device__ __forceinline__ uint32_t brev(uint32_t x, uint32_t r) { return r ? __brev(x) >> (32 - r) : 0; }

struct Tw { const uint64_t *lo, *hi; uint32_t h; };              /* w^e R = mmul(lo[e & (2^h-1)], hi[e >> h]) */
template <int PI> __device__ __forceinline__ uint64_t twid(const Tw &T, uint64_t e) {
  return mmul<PI>(__ldg(T.lo + (e & ((1ull << T.h) - 1))), __ldg(T.hi + (e >> T.h)));
}

struct PassP {
  uint64_t *d;
  uint64_t bo_stride;       /* elements between batch rows */
  uint64_t nPanels;         /* batch * N / Lcur */
  uint32_t r, logW, logQ, logInner, logLcur, logHi, nTab;
  Tw tw;                    /* table of order 2^nTab for the 4-step twiddle (direction matches the pass) */
  const uint64_t *wloc;     /* w_4096^j R (or its inverse), j < 2048 */
  const uint64_t *wloci;    /* CONV: the inverse local table */
  const uint64_t *src;      /* first forward pass: operand limbs (else null) */
  uint64_t srclen, sc;
  const uint64_t *Y;        /* CONV: other transform (null: square) */
  uint64_t ysc;
  uint64_t *dst;            /* last pass: write elements < dstlen to dst instead of d (compact residues) */
  uint64_t dstlen;
};

/* butterflies of stage st (bit lb + st) on the register group: the twiddle of butterfly m depends only on lo and
 * m mod 2^st, so 2^st loads serve the stage; LB0 (lb = 0, lo = 0): twiddle 1 for m mod 2^st = 0, no multiply */
template <int PI, int RHO, bool INV, bool LB0>
__device__ __forceinline__ void stage(uint64_t (&x)[1 << RHO], int st, uint32_t lb, uint32_t lo, const uint64_t *wloc) {
  const uint32_t sp = lb + st;
  uint64_t w[1 << (RHO - 1)];
#pragma unroll
  for (int mm = 0; mm < (1 << (RHO - 1)); mm++)
    if (mm < (1 << st)) w[mm] = __ldg(wloc + ((lo | ((uint32_t)mm << lb)) << (11 - sp)));
#pragma unroll
  for (int m = 0; m < (1 << RHO); m++)
    if (!(m & (1 << st))) {
      const int mm = m & ((1 << st) - 1);
      const bool one = LB0 && mm == 0;
      const uint64_t u = x[m];
      if (!INV) {
        const uint64_t v = x[m | (1 << st)];
        x[m] = madd<PI>(u, v);
        const uint64_t d = msub<PI>(u, v);
        x[m | (1 << st)] = one ? d : mmul<PI>(d, w[mm]);
      } else {
        const uint64_t v = one ? x[m | (1 << st)] : mmul<PI>(x[m | (1 << st)], w[mm]);
        x[m] = madd<PI>(u, v);
        x[m | (1 << st)] = msub<PI>(u, v);
      }
    }
}
template <int PI, int RHO, bool INV, bool LB0>
__device__ __forceinline__ void round_rho_t(uint64_t *sm, uint32_t lb, uint32_t logW, uint32_t tile, const uint64_t *wloc) {
  const uint32_t ngroups = tile >> RHO;
  for (uint32_t g = threadIdx.x; g < ngroups; g += NT) {
    const uint32_t c = g & ((1u << logW) - 1), rest = g >> logW;
    const uint32_t lo = LB0 ? 0 : rest & ((1u << lb) - 1), hi = rest >> lb;
    const uint32_t base = (hi << (lb + RHO)) | lo;
    uint64_t x[1 << RHO];
#pragma unroll
    for (int m = 0; m < (1 << RHO); m++) x[m] = sm[pidx(((base | ((uint32_t)m << lb)) << logW) + c)];
    if (!INV) {
#pragma unroll
      for (int st = RHO - 1; st >= 0; st--) stage<PI, RHO, INV, LB0>(x, st, lb, lo, wloc);
    } else {
#pragma unroll
      for (int st = 0; st < RHO; st++) stage<PI, RHO, INV, LB0>(x, st, lb, lo, wloc);
    }
#pragma unroll
    for (int m = 0; m < (1 << RHO); m++) sm[pidx(((base | ((uint32_t)m << lb)) << logW) + c)] = x[m];
  }
}
template <int PI, int RHO, bool INV>
__device__ __forceinline__ void round_rho(uint64_t *sm, uint32_t lb, uint32_t logW, uint32_t tile, const uint64_t *wloc) {
  if (lb == 0) round_rho_t<PI, RHO, INV, true>(sm, lb, logW, tile, wloc);
  else round_rho_t<PI, RHO, INV, false>(sm, lb, logW, tile, wloc);
}

template <int PI, bool INV>
__device__ __forceinline__ void local_dft(uint64_t *sm, uint32_t r, uint32_t logW, uint32_t tile, const uint64_t *wloc) {
  const uint32_t r0 = r % 3 ? r % 3 : 3;   /* rounds: r0 on the top bits, then radix 8 */
  const uint32_t nr = (r - r0) / 3 + 1;
  for (uint32_t q = 0; q < nr; q++) {
    const uint32_t j = INV ? nr - 1 - q : q;               /* DIF: top bits first; DIT: low bits first */
    const uint32_t rho = j == 0 ? r0 : 3, lb = j == 0 ? r - r0 : r - r0 - 3 * j;
    __syncthreads();
    if (rho == 3) round_rho<PI, 3, INV>(sm, lb, logW, tile, wloc);
    else if (rho == 2) round_rho<PI, 2, INV>(sm, lb, logW, tile, wloc);
    else round_rho<PI, 1, INV>(sm, lb, logW, tile, wloc);
  }
  __syncthreads();
}

/* One pass. CONV (contiguous last level only): DIF, times Y (the other operand's finished transform, or X itself
 * when Y is null) and ysc/R if ysc, then DIT: the last forward pass, the pointwise product and the first inverse
 * pass in one round trip. src (forward only): read limbs from src[0..srclen) (reduced, zero-padded, times sc/R if
 * sc) instead of d: the first pass reads the operand directly. */
template <int PI, bool INV, bool CONTIG, bool CONV, uint32_t TL>
__global__ void __launch_bounds__(NT) k_pass(PassP P) {
  extern __shared__ uint64_t sm[];
  constexpr uint32_t IT = TL / NT;
  const uint32_t r = P.r, logW = P.logW, tile = 1u << (r + logW);
  const bool twd = !CONTIG && P.logLcur > r;               /* S > 1 */
  uint64_t base, panel0 = 0, q0 = 0;
  if (CONTIG) {
    panel0 = (uint64_t)blockIdx.x << logW;
    base = panel0 << r;
  } else {
    const uint64_t blk = blockIdx.x;
    const uint32_t lcb = P.logQ - logW;
    const uint64_t pan = blk >> lcb, cb = blk & ((1ull << lcb) - 1);
    const uint64_t bo = pan >> P.logHi, hi = pan & ((1ull << P.logHi) - 1);
    q0 = cb << logW;
    base = bo * P.bo_stride + ((hi << P.logLcur) << P.logInner) + q0;
  }
  const uint64_t tshift = P.nTab - P.logLcur;
  uint64_t v[IT];
#pragma unroll
  for (uint32_t it = 0; it < IT; it++) {                   /* all loads first: they overlap */
    const uint32_t e = threadIdx.x + it * NT;
    v[it] = 0;
    if (e < tile) {
      uint64_t g; bool ok = true;
      if (CONTIG) { g = base + e; ok = panel0 + (e >> r) < P.nPanels; }
      else g = base + ((uint64_t)(e >> logW) << P.logQ) + (e & ((1u << logW) - 1));
      if (!INV && P.src) v[it] = ok && g < P.srclen ? __ldg(P.src + g) : 0;
      else if (ok) v[it] = P.d[g];
    }
  }
#pragma unroll
  for (uint32_t it = 0; it < IT; it++) {
    const uint32_t e = threadIdx.x + it * NT;
    if (e < tile) {
      uint32_t i, c;
      if (CONTIG) { c = e >> r; i = e & ((1u << r) - 1); }
      else { i = e >> logW; c = e & ((1u << logW) - 1); }
      uint64_t x = v[it];
      if (!INV && P.src) { x = mred<PI>(x); if (P.sc) x = mmul<PI>(x, P.sc); }
      if (INV && twd) {
        const uint64_t t = (q0 + c) >> P.logInner;
        x = mmul<PI>(x, twid<PI>(P.tw, (t * brev(i, r)) << tshift));
      }
      sm[pidx((i << logW) + c)] = x;
    }
  }
  local_dft<PI, CONV ? false : INV>(sm, r, logW, tile, P.wloc);
  if (CONV) {
    for (uint32_t e = threadIdx.x; e < tile; e += NT) {
      const uint32_t c = e >> r, i = e & ((1u << r) - 1);
      if (panel0 + c < P.nPanels) {
        const uint32_t s = pidx((i << logW) + c);
        const uint64_t x = sm[s], y = P.Y ? __ldg(P.Y + base + e) : x;
        const uint64_t m = mmul<PI>(x, y);
        sm[s] = P.ysc ? mmul<PI>(m, P.ysc) : m;
      }
    }
    local_dft<PI, true>(sm, r, logW, tile, P.wloci);
  }
  for (uint32_t e = threadIdx.x; e < tile; e += NT) {
    uint32_t i, c;
    uint64_t g, x;
    if (CONTIG) {
      c = e >> r; i = e & ((1u << r) - 1);
      if (panel0 + c >= P.nPanels) continue;
      g = base + e;
      x = sm[pidx((i << logW) + c)];
    } else {
      i = e >> logW; c = e & ((1u << logW) - 1);
      x = sm[pidx((i << logW) + c)];
      if (!INV && twd) {
        const uint64_t t = (q0 + c) >> P.logInner;
        x = mmul<PI>(x, twid<PI>(P.tw, (t * brev(i, r)) << tshift));
      }
      g = base + ((uint64_t)i << P.logQ) + c;
    }
    if (P.dst) { if (g < P.dstlen) P.dst[g] = x; }
    else P.d[g] = x;
  }
}

/* X[i] = (i < len ? src[i] mod p : 0) (times sc/R if sc) */
template <int PI> __global__ void k_prep(uint64_t *X, uint64_t L, const uint64_t *src, uint64_t len, uint64_t sc) {
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < L; i += (uint64_t)gridDim.x * blockDim.x) {
    uint64_t v = i < len ? mred<PI>(src[i]) : 0;
    X[i] = sc ? mmul<PI>(v, sc) : v;
  }
}
/* X[i] = sum_s src_s[i] mod p (times sc/R): the coefficient-wise sum of the addends (no carries needed) */
template <int PI> __global__ void k_prep_sum(uint64_t *X, uint64_t L, const uint64_t *S, const uint64_t *off,
                                            const uint64_t *len, int ns, uint64_t sc) {
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < L; i += (uint64_t)gridDim.x * blockDim.x) {
    uint64_t v = 0;
    for (int s = 0; s < ns; s++)
      if (i < len[s]) v = madd<PI>(v, mred<PI>(S[off[s] + i]));
    X[i] = sc ? mmul<PI>(v, sc) : v;
  }
}
/* X = X * Y / R (then * sc / R if sc); inputs reduced first when red */
template <int PI> __global__ void k_pw(uint64_t *X, const uint64_t *Y, uint64_t L, uint64_t sc, int red) {
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < L; i += (uint64_t)gridDim.x * blockDim.x) {
    uint64_t x = X[i], y = Y[i];
    if (red) { x = mred<PI>(x); y = mred<PI>(y); }
    uint64_t v = mmul<PI>(x, y);
    X[i] = sc ? mmul<PI>(v, sc) : v;
  }
}
template <int PI> __global__ void k_scale(uint64_t *X, uint64_t L, uint64_t sc) {
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < L; i += (uint64_t)gridDim.x * blockDim.x)
    X[i] = mmul<PI>(X[i], sc);
}
template <int PI> __global__ void k_reduce(uint64_t *X, uint64_t L) {
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < L; i += (uint64_t)gridDim.x * blockDim.x)
    X[i] = mred<PI>(X[i]);
}
/* Bailey twist: D[s*ld + m] *= w_N^(brev_l1(s0 + s) * (m0 + m)) for s < rows, m < cols (table of order N) */
template <int PI> __global__ void k_twist(uint64_t *D, uint64_t ld, uint64_t rows, uint32_t logCols, uint64_t m0,
                                         uint64_t s0, uint32_t l1, Tw T) {
  const uint64_t tot = rows << logCols;
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < tot; i += (uint64_t)gridDim.x * blockDim.x) {
    const uint64_t s = i >> logCols, m = i & ((1ull << logCols) - 1);
    const uint64_t e = (uint64_t)brev((uint32_t)(s0 + s), l1) * (m0 + m);
    D[s * ld + m] = mmul<PI>(D[s * ld + m], twid<PI>(T, e));
  }
}
/* fold rows r >= R' into r mod R' (column-chunk layout, ld columns) */
template <int PI> __global__ void k_fold(uint64_t *D, uint64_t ld, uint64_t Rp, uint64_t Rx) {
  const uint64_t tot = Rp * ld;
  for (uint64_t i = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; i < tot; i += (uint64_t)gridDim.x * blockDim.x) {
    uint64_t v = mred<PI>(D[i]);
    for (uint64_t r = i / ld + Rp; r < Rx; r += Rp) v = madd<PI>(v, mred<PI>(D[r * ld + i % ld]));
    D[i] = v;
  }
}
/* truncated inverse column FFT steps (rows [o, o+2h) of a column chunk, all ld columns; level root w_{2h}) */
template <int PI> __global__ void k_itft_v(uint64_t *D, uint64_t ld, uint64_t o, uint64_t h, uint64_t m,
                                          uint64_t usc, Tw T, uint32_t tsh) {
  const uint64_t tot = (h - m) * ld;
  for (uint64_t q = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; q < tot; q += (uint64_t)gridDim.x * blockDim.x) {
    const uint64_t i = m + q / ld, c = q % ld;
    const uint64_t u = mmul<PI>(D[(o + i) * ld + c], usc), x = D[(o + h + i) * ld + c];
    D[(o + h + i) * ld + c] = mmul<PI>(msub<PI>(u, madd<PI>(x, x)), twid<PI>(T, i << tsh));
  }
}
template <int PI> __device__ __forceinline__ uint64_t mhalf(uint64_t x) {
  return (x & 1) ? (x >> 1) + (Pr<PI>::p >> 1) + 1 : x >> 1;
}
template <int PI> __global__ void k_itft_comb(uint64_t *D, uint64_t ld, uint64_t o, uint64_t h, uint64_t usc, Tw Ti,
                                             uint32_t tsh) {
  const uint64_t tot = h * ld;
  for (uint64_t q = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; q < tot; q += (uint64_t)gridDim.x * blockDim.x) {
    const uint64_t i = q / ld, c = q % ld;
    const uint64_t u = mmul<PI>(D[(o + i) * ld + c], usc);
    const uint64_t d = mmul<PI>(D[(o + h + i) * ld + c], twid<PI>(Ti, i << tsh));
    D[(o + i) * ld + c] = mhalf<PI>(madd<PI>(u, d));
    D[(o + h + i) * ld + c] = mhalf<PI>(msub<PI>(u, d));
  }
}
template <int PI> __global__ void k_itft_fold(uint64_t *D, uint64_t ld, uint64_t o, uint64_t h, uint64_t k, int sgn) {
  const uint64_t tot = (h - k) * ld;
  for (uint64_t q = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; q < tot; q += (uint64_t)gridDim.x * blockDim.x) {
    const uint64_t i = k + q / ld, c = q % ld;
    const uint64_t a = D[(o + i) * ld + c], b = D[(o + h + i) * ld + c];
    D[(o + i) * ld + c] = sgn > 0 ? madd<PI>(a, b) : msub<PI>(a, b);
  }
}

/* ---- Garner CRT + carry */
struct CrtC { uint64_t inv01R, p0m2R, inv012R, q0, q1; };
__device__ __forceinline__ void garner(uint64_t r0, uint64_t r1, uint64_t r2, const CrtC &C, uint64_t &c0,
                                       uint64_t &c1, uint64_t &c2) {
  const uint64_t p0 = Pr<0>::p;
  const uint64_t x0 = mred<0>(r0), x1 = mred<1>(r1), x2 = mred<2>(r2);
  const uint64_t t1 = mmul<1>(msub<1>(x1, mred<1>(x0)), C.inv01R);
  uint64_t vlo = p0 * t1, vhi = __umul64hi(p0, t1);
  vlo += x0; vhi += vlo < x0;                                    /* v = x0 + p0 t1 < p0 p1 */
  const uint64_t vm2 = madd<2>(mred<2>(x0), mmul<2>(mred<2>(t1), C.p0m2R));
  const uint64_t t2 = mmul<2>(msub<2>(x2, vm2), C.inv012R);
  /* c = v + (q1:q0) t2 */
  uint64_t a0 = C.q0 * t2, a1 = __umul64hi(C.q0, t2);
  uint64_t b1 = C.q1 * t2, b2 = __umul64hi(C.q1, t2);
  a1 += b1; b2 += a1 < b1;
  c0 = a0 + vlo; uint64_t cy = c0 < vlo;
  uint64_t s1 = a1 + vhi; uint64_t cy1 = s1 < vhi;
  c1 = s1 + cy; cy1 += c1 < cy;
  c2 = b2 + cy1;
}

enum { CS_KILL = 0, CS_GEN = 1, CS_PROP = 2 };
struct CarryOp {
  __device__ __forceinline__ uint8_t operator()(uint8_t a, uint8_t b) const { return b == CS_PROP ? a : b; }
};
/* add the previous chunk's overflow (a0, a1, a2) into a chunk of cl limbs (W(l) = limb l) and return its 1-bit
 * carry state: GEN = a carry leaves it, PROP = it is all ones (passes a carry-in on), KILL = neither. ones = limbs
 * 3.. were all ones before. Only a full chunk reports a state; a short (last) chunk truncates. */
template <class Wf>
__device__ __forceinline__ uint8_t chunk_add(Wf W, uint32_t cl, uint64_t a0, uint64_t a1, uint64_t a2, bool ones) {
  if (cl < 3) {
    const uint64_t add[3] = {a0, a1, a2};
    uint64_t cy = 0;
    for (uint32_t l = 0; l < cl; l++) {
      uint64_t t = W(l) + add[l]; uint64_t c2 = t < add[l];
      W(l) = t + cy; cy = c2 + (W(l) < cy);
    }
    return CS_KILL;
  }
  uint64_t z0 = W(0), z1 = W(1), z2 = W(2);
  z0 += a0; uint64_t cy = z0 < a0;
  uint64_t t = z1 + a1; uint64_t c2 = t < a1; z1 = t + cy; c2 += z1 < cy;
  t = z2 + a2; uint64_t c3 = t < a2; z2 = t + c2; c3 += z2 < c2;
  W(0) = z0; W(1) = z1; W(2) = z2;
  if (c3) {
    uint32_t l = 3;
    for (; l < cl; l++) { if (++W(l)) break; }
    return l == cl && cl == CRT_CH ? CS_GEN : CS_KILL;
  }
  return cl == CRT_CH && ones && (z0 & z1 & z2) == ~0ull ? CS_PROP : CS_KILL;
}

/* phase A: coefficients -> limbs within each 16-limb chunk, and each chunk but a block's first takes its
 * predecessor's overflow (< 2^129) in shared memory, leaving its 1-bit carry state in st. hib[b] / upb[b] = the
 * overflow of block b's last chunk / limbs 3..15 of its first chunk all ones, for k_crtB. */
__global__ void __launch_bounds__(256) k_crtA(const uint64_t *r0, const uint64_t *r1, const uint64_t *r2,
                                              uint64_t ncoef, uint64_t nl, uint64_t *z, uint64_t *hib,
                                              uint8_t *upb, uint8_t *st, CrtC C) {
  constexpr uint32_t NCH = CRT_BL / CRT_CH;
  __shared__ uint64_t s0[CRT_BL + CRT_BL / 16], s1[CRT_BL + CRT_BL / 16], s2[CRT_BL + CRT_BL / 16];
  __shared__ uint64_t hs[3][NCH];
  __shared__ uint8_t ups[NCH];
  const uint64_t base = (uint64_t)blockIdx.x * CRT_BL;
  for (uint32_t e = threadIdx.x; e < CRT_BL; e += 256) {
    const uint64_t j = base + e;
    uint64_t c0 = 0, c1 = 0, c2 = 0;
    if (j < ncoef) garner(r0[j], r1[j], r2[j], C, c0, c1, c2);
    s0[pidx(e)] = c0; s1[pidx(e)] = c1; s2[pidx(e)] = c2;
  }
  __syncthreads();
  const uint32_t t = threadIdx.x;
  const uint64_t k = base / CRT_CH + t;
  const bool live = t < NCH && k * CRT_CH < nl;
  uint32_t cl = 0;
  if (live) {
    const uint64_t rem = nl - k * CRT_CH;
    cl = rem < CRT_CH ? (uint32_t)rem : CRT_CH;
    uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    uint32_t ones = 1;
    for (uint32_t s = 0; s < cl; s++) {
      const uint32_t e = pidx(t * CRT_CH + s);
      const uint64_t c0 = s0[e], c1 = s1[e], c2 = s2[e];
      a0 += c0; uint64_t cy = a0 < c0;
      uint64_t u = a1 + c1; uint64_t cy2 = u < c1; a1 = u + cy; cy2 += a1 < cy;
      u = a2 + c2; uint64_t cy3 = u < c2; a2 = u + cy2; cy3 += a2 < cy2;
      a3 += cy3;
      s0[e] = a0;
      if (s >= 3) ones &= a0 == ~0ull;
      a0 = a1; a1 = a2; a2 = a3; a3 = 0;
    }
    hs[0][t] = a0; hs[1][t] = a1; hs[2][t] = a2; ups[t] = (uint8_t)ones;
  }
  __syncthreads();
  if (live && t > 0) {
    auto W = [&](uint32_t l) -> uint64_t & { return s0[pidx(t * CRT_CH + l)]; };
    st[k] = chunk_add(W, cl, hs[0][t - 1], hs[1][t - 1], hs[2][t - 1], ups[t]);
  }
  if (t == 0) {
    const uint64_t left = (nl - base + CRT_CH - 1) / CRT_CH;          /* live chunks in this block */
    const uint32_t last = left < NCH ? (uint32_t)left - 1 : NCH - 1;
    hib[3 * blockIdx.x] = hs[0][last]; hib[3 * blockIdx.x + 1] = hs[1][last]; hib[3 * blockIdx.x + 2] = hs[2][last];
    upb[blockIdx.x] = ups[0];
  }
  __syncthreads();
  for (uint32_t e = threadIdx.x; e < CRT_BL; e += 256)
    if (base + e < nl) z[base + e] = s0[pidx(e)];
}
/* phase B: the first chunk of block b takes block b-1's last overflow (block 0: the range's carry-in ci) */
__global__ void k_crtB(uint64_t *z, uint64_t nl, const uint64_t *hib, const uint8_t *upb, uint8_t *st, uint64_t nblk,
                       uint64_t ci0, uint64_t ci1, uint64_t ci2) {
  for (uint64_t b = blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; b < nblk; b += (uint64_t)gridDim.x * blockDim.x) {
    uint64_t a0 = ci0, a1 = ci1, a2 = ci2;
    if (b) { a0 = hib[3 * b - 3]; a1 = hib[3 * b - 2]; a2 = hib[3 * b - 1]; }
    uint64_t *w = z + b * CRT_BL;
    const uint64_t rem = nl - b * CRT_BL;
    const uint32_t cl = rem < CRT_CH ? (uint32_t)rem : CRT_CH;
    auto W = [&](uint32_t l) -> uint64_t & { return w[l]; };
    st[b * (CRT_BL / CRT_CH)] = chunk_add(W, cl, a0, a1, a2, upb[b] != 0);
  }
}
/* phase D: carry-in of chunk k is the scanned state of k-1 */
__global__ void k_crtD(uint64_t *z, uint64_t nl, const uint8_t *pre, uint64_t nch) {
  for (uint64_t k = 1 + blockIdx.x * (uint64_t)blockDim.x + threadIdx.x; k < nch; k += (uint64_t)gridDim.x * blockDim.x) {
    if (pre[k - 1] != CS_GEN) continue;
    uint64_t *w = z + k * CRT_CH;
    const uint64_t rem = nl - k * CRT_CH;
    const uint32_t cl = rem < CRT_CH ? (uint32_t)rem : CRT_CH;
    for (uint32_t l = 0; l < cl; l++) if (++w[l]) break;
  }
}

/* ------------------------------------------------------------------------------------------------ host state */
struct Tab { uint64_t *lo = nullptr, *hi = nullptr; uint32_t h = 0; };
enum { WS_A, WS_B, WS_R0, WS_R1, WS_R2, WS_Y, WS_Y1, WS_Y2, WS_AUX, WS_CUB, WS_P, NWS };

static std::mutex g_mu;
static bool g_init = false;
static int g_dev = 0;
static cudaStream_t g_s, g_c;              /* compute, and host-to-device copies that overlap it */
static cudaEvent_t g_ev[4], g_eb, g_ea;
static uint64_t *g_wloc[3][2];
static Tab g_tab[3][2][47];
static void *g_ws[NWS];
static size_t g_wsz[NWS];
static CrtC g_crt;
static unsigned long g_nmul, g_npre;
static double g_tt, g_th2d, g_tk, g_td2h;
static int g_max_grid;

#define CK(x) do { if ((x) != cudaSuccess) return 0; } while (0)

static void ws_release(void) {
  for (int i = 0; i < NWS; i++) { if (g_ws[i]) cudaFree(g_ws[i]); g_ws[i] = nullptr; g_wsz[i] = 0; }
}
static size_t ws_cached(void) { size_t s = 0; for (int i = 0; i < NWS; i++) s += g_wsz[i]; return s; }
static unsigned g_inuse;       /* slots handed out during the current call */
/* device workspace slot of at least bytes (contents not kept on growth); when VRAM is short, the cached slots this
 * call has not used are dropped first */
static void *ws(int slot, size_t bytes) {
  bytes = (bytes + 255) & ~(size_t)255;
  if (bytes == 0) bytes = 256;
  if (g_wsz[slot] < bytes) {
    if (g_ws[slot]) cudaFree(g_ws[slot]);
    g_ws[slot] = nullptr; g_wsz[slot] = 0;
    void *p = nullptr;
    if (cudaMalloc(&p, bytes) != cudaSuccess) {
      cudaGetLastError();
      for (int i = 0; i < NWS; i++)
        if (i != slot && !(g_inuse & (1u << i)) && g_ws[i]) { cudaFree(g_ws[i]); g_ws[i] = nullptr; g_wsz[i] = 0; }
      if (cudaMalloc(&p, bytes) != cudaSuccess) { cudaGetLastError(); return nullptr; }
    }
    g_ws[slot] = p; g_wsz[slot] = bytes;
  }
  g_inuse |= 1u << slot;
  return g_ws[slot];
}
/* start of a GPU call (lock held) */
static bool begin_op(void) {
  if (!g_init || cudaSetDevice(g_dev) != cudaSuccess) return false;
  g_inuse = 0;
  return true;
}
/* free VRAM usable by this call: what the device has free plus what our cache holds */
static size_t g_cap;           /* GPU_NTT_BUDGET_MB: test knob capping the per-call device budget */
static size_t vram_budget(void) {
  size_t fr = 0, tot = 0;
  if (cudaMemGetInfo(&fr, &tot) != cudaSuccess) return 0;
  size_t b = fr + ws_cached();
  size_t keep = (size_t)384 << 20;
  b = b > keep ? b - keep : 0;
  return g_cap && g_cap < b ? g_cap : b;
}

static Tab *tab(int pi, int inv, unsigned n) {
  Tab &T = g_tab[pi][inv][n];
  if (T.lo) return &T;
  uint64_t p = HP[pi], w = hroot(pi, n);
  if (inv) w = hinv(w, p);
  unsigned h = (n + 1) / 2;
  size_t nlo = (size_t)1 << h, nhi = (size_t)1 << (n - h);
  std::vector<uint64_t> lo(nlo), hi(nhi);
  uint64_t x = 1;
  for (size_t i = 0; i < nlo; i++) { lo[i] = hmont(x, p); x = hmul(x, w, p); }
  uint64_t wh = x, y = 1;                                       /* x = w^(2^h) */
  for (size_t i = 0; i < nhi; i++) { hi[i] = hmont(y, p); y = hmul(y, wh, p); }
  if (cudaMalloc(&T.lo, (nlo + nhi) * 8) != cudaSuccess) { cudaGetLastError(); T.lo = nullptr; return nullptr; }
  T.hi = T.lo + nlo; T.h = h;
  if (cudaMemcpy(T.lo, lo.data(), nlo * 8, cudaMemcpyHostToDevice) != cudaSuccess ||
      cudaMemcpy(T.hi, hi.data(), nhi * 8, cudaMemcpyHostToDevice) != cudaSuccess) {
    cudaFree(T.lo); T.lo = T.hi = nullptr; return nullptr;
  }
  return &T;
}

static unsigned grid_for(uint64_t n) {
  uint64_t g = (n + 255) / 256;
  if (g > (uint64_t)g_max_grid) g = (uint64_t)g_max_grid;
  return g ? (unsigned)g : 1u;
}

/* ---- transform driver */
static void plan(unsigned n, unsigned logInner, std::vector<unsigned> &rs) {
  rs.clear();
  if (n == 0) return;
  unsigned rem = n, last = 0;
  if (logInner == 0) { last = n < RC ? n : RC; rem = n - last; }
  if (rem) {
    unsigned g = (rem + 8) / 9;
    for (unsigned i = 0; i < g; i++) rs.push_back(rem / g + (i < rem % g ? 1 : 0));
  }
  if (last) rs.push_back(last);
}

/* options: src = the first forward pass reads limbs (reduced, zero-padded, times sc/R); conv = forward, then the
 * fused last-level DIF * Y (null: square) * ysc/R + DIT, then the rest of the inverse */
struct NttOpt {
  const uint64_t *src = nullptr; uint64_t srclen = 0, sc = 0;
  bool conv = false; const uint64_t *Y = nullptr; uint64_t ysc = 0;
  uint64_t *dst = nullptr; uint64_t dstlen = 0;   /* the last pass writes [0, dstlen) to dst */
};
template <int PI>
static void launch_pass(const PassP &P, bool inv, bool contig, bool conv, unsigned grid, size_t smem, bool big) {
  if (conv) k_pass<PI, false, true, true, TILE_C><<<grid, NT, smem, g_s>>>(P);
  else if (contig) {
    if (inv) k_pass<PI, true, true, false, TILE_C><<<grid, NT, smem, g_s>>>(P);
    else k_pass<PI, false, true, false, TILE_C><<<grid, NT, smem, g_s>>>(P);
  } else if (big) {
    if (inv) k_pass<PI, true, false, false, TILE><<<grid, NT, smem, g_s>>>(P);
    else k_pass<PI, false, false, false, TILE><<<grid, NT, smem, g_s>>>(P);
  } else {
    if (inv) k_pass<PI, true, false, false, TILE_C><<<grid, NT, smem, g_s>>>(P);
    else k_pass<PI, false, false, false, TILE_C><<<grid, NT, smem, g_s>>>(P);
  }
}
template <int PI>
static int ntt_t(bool inv, uint64_t *d, unsigned n, uint64_t batch, unsigned logInner, unsigned nTab,
                 const NttOpt &o = NttOpt()) {
  if (batch == 0) return 1;
  if (n == 0 && !o.conv && !o.src) return 1;
  std::vector<unsigned> rs;
  plan(n, logInner, rs);
  if (rs.empty()) return 0;                        /* n = 0 with a fused step: not used */
  Tab *Tf = tab(PI, 0, nTab), *Ti = tab(PI, 1, nTab);
  if (!Tf || !Ti) return 0;
  const size_t np = rs.size();
  std::vector<unsigned> lcur(np);          /* log Lcur before pass j */
  unsigned c = n;
  for (size_t j = 0; j < np; j++) { lcur[j] = c; c -= rs[j]; }
  /* the pass sequence: (pass index, direction); conv merges the last forward and the first inverse pass */
  std::vector<std::pair<size_t, int>> seq;        /* dir 0 fwd, 1 inv, 2 conv */
  if (o.conv) {
    for (size_t j = 0; j + 1 < np; j++) seq.push_back({j, 0});
    seq.push_back({np - 1, 2});
    for (size_t j = np - 1; j-- > 0;) seq.push_back({j, 1});
  } else {
    for (size_t q = 0; q < np; q++) seq.push_back({inv ? np - 1 - q : q, inv ? 1 : 0});
  }
  bool first = true;
  for (size_t q = 0; q < seq.size(); q++) {
    const auto &st = seq[q];
    const size_t j = st.first;
    const int dir = st.second;
    const bool pinv = dir == 1;
    const Tab *T = pinv ? Ti : Tf;
    PassP P;
    memset(&P, 0, sizeof P);
    P.d = d; P.bo_stride = (uint64_t)1 << (n + logInner);
    P.r = rs[j]; P.logLcur = lcur[j]; P.logInner = logInner; P.logHi = n - lcur[j];
    P.nTab = nTab; P.tw = Tw{T->lo, T->hi, T->h}; P.wloc = g_wloc[PI][pinv]; P.wloci = g_wloc[PI][1];
    P.nPanels = batch << P.logHi;
    if (first && dir != 1 && o.src) { P.src = o.src; P.srclen = o.srclen; P.sc = o.sc; }
    if (dir == 2) { P.Y = o.Y; P.ysc = o.ysc; }
    if (q + 1 == seq.size() && o.dst) { P.dst = o.dst; P.dstlen = o.dstlen; }
    first = false;
    const unsigned S = lcur[j] - rs[j];
    const bool contig = logInner == 0 && S == 0;
    if (dir == 2 && !contig) return 0;
    P.logQ = S + logInner;
    unsigned grid;
    if (contig) {
      unsigned lw = RC - P.r;
      while (lw > 0 && ((uint64_t)1 << (lw - 1)) >= P.nPanels) lw--;
      P.logW = lw;
      grid = (unsigned)((P.nPanels + ((uint64_t)1 << lw) - 1) >> lw);
    } else {                                     /* 2048-word tiles while rows stay >= 8 words, else 4096 */
      const unsigned lt = P.r <= RC - 3 ? RC : 12;
      P.logW = P.logQ < lt - P.r ? P.logQ : lt - P.r;
      grid = (unsigned)(P.nPanels << (P.logQ - P.logW));
    }
    const uint32_t tl = 1u << (P.r + P.logW);
    const size_t smem = (size_t)(tl + tl / 16) * 8;
    launch_pass<PI>(P, pinv, contig, dir == 2, grid, smem, tl > TILE_C);
  }
  return cudaGetLastError() == cudaSuccess;
}
static int ntt(int pi, bool inv, uint64_t *d, unsigned n, uint64_t batch, unsigned logInner, unsigned nTab,
               const NttOpt &o = NttOpt()) {
  switch (pi) {
    case 0: return ntt_t<0>(inv, d, n, batch, logInner, nTab, o);
    case 1: return ntt_t<1>(inv, d, n, batch, logInner, nTab, o);
    default: return ntt_t<2>(inv, d, n, batch, logInner, nTab, o);
  }
}
#define PI_LAUNCH(pi, kern, grid, ...)                                                         \
  do {                                                                                         \
    if ((pi) == 0) kern<0><<<(grid), 256, 0, g_s>>>(__VA_ARGS__);                              \
    else if ((pi) == 1) kern<1><<<(grid), 256, 0, g_s>>>(__VA_ARGS__);                         \
    else kern<2><<<(grid), 256, 0, g_s>>>(__VA_ARGS__);                                        \
  } while (0)

/* exact CRT + carry for one range: z[0..nl) += carry_in, coefficients [0..ncoef) (ncoef <= nl); carry_out (if
 * nonnull, needs nl % 16 == 0) = what leaves limb nl-1 */
static int crt_range(uint64_t *dz, uint64_t nl, const uint64_t *d0, const uint64_t *d1, const uint64_t *d2,
                     uint64_t ncoef, const uint64_t ci[3], uint64_t co[3]) {
  if (nl == 0) { if (co) co[0] = ci[0], co[1] = ci[1], co[2] = ci[2]; return 1; }
  const uint64_t nch = (nl + CRT_CH - 1) / CRT_CH, nblk = (nl + CRT_BL - 1) / CRT_BL;
  size_t cub_bytes = 0;
  uint8_t *dummy = nullptr;
  cub::DeviceScan::InclusiveScan((void *)nullptr, cub_bytes, dummy, dummy, CarryOp(), (int64_t)nch, g_s);
  const size_t hb = (nblk * 24 + 255) & ~(size_t)255, ub = (nblk + 255) & ~(size_t)255, sb = (nch + 255) & ~(size_t)255;
  uint8_t *aux = (uint8_t *)ws(WS_AUX, hb + ub + 2 * sb);
  void *ct = ws(WS_CUB, cub_bytes);
  if (!aux || !ct) return 0;
  uint64_t *hib = (uint64_t *)aux;
  uint8_t *upb = aux + hb, *st = upb + ub, *pre = st + sb;
  k_crtA<<<(unsigned)nblk, 256, 0, g_s>>>(d0, d1, d2, ncoef, nl, dz, hib, upb, st, g_crt);
  k_crtB<<<grid_for(nblk), 256, 0, g_s>>>(dz, nl, hib, upb, st, nblk, ci[0], ci[1], ci[2]);
  CK(cub::DeviceScan::InclusiveScan(ct, cub_bytes, st, pre, CarryOp(), (int64_t)nch, g_s));
  k_crtD<<<grid_for(nch), 256, 0, g_s>>>(dz, nl, pre, nch);
  CK(cudaGetLastError());
  if (co) {
    uint64_t h[3]; uint8_t s;
    CK(cudaMemcpyAsync(h, hib + 3 * (nblk - 1), 24, cudaMemcpyDeviceToHost, g_s));
    CK(cudaMemcpyAsync(&s, pre + nch - 1, 1, cudaMemcpyDeviceToHost, g_s));
    CK(cudaStreamSynchronize(g_s));
    uint64_t c = s == CS_GEN;
    co[0] = h[0] + c; c = co[0] < c;
    co[1] = h[1] + c; c = co[1] < c;
    co[2] = h[2] + c;
  }
  return 1;
}

/* ------------------------------------------------------------------------------------------------ lifecycle */
extern "C" int gpu_ntt_init(int device_id) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_init) return 0;
  int nd = 0;
  if (cudaGetDeviceCount(&nd) != cudaSuccess || nd <= 0) { cudaGetLastError(); return -1; }
  if (device_id < 0 || device_id >= nd) device_id = 0;
  if (cudaSetDevice(device_id) != cudaSuccess) return -1;
  g_dev = device_id;
  if (cudaStreamCreateWithFlags(&g_s, cudaStreamNonBlocking) != cudaSuccess) return -1;
  if (cudaStreamCreateWithFlags(&g_c, cudaStreamNonBlocking) != cudaSuccess) return -1;
  for (int i = 0; i < 4; i++) if (cudaEventCreate(&g_ev[i]) != cudaSuccess) return -1;
  if (cudaEventCreateWithFlags(&g_eb, cudaEventDisableTiming) != cudaSuccess) return -1;
  if (cudaEventCreateWithFlags(&g_ea, cudaEventDisableTiming) != cudaSuccess) return -1;
  int sms = 0;
  cudaDeviceGetAttribute(&sms, cudaDevAttrMultiProcessorCount, device_id);
  g_max_grid = sms > 0 ? sms * 16 : 1024;
  const char *cap = getenv("GPU_NTT_BUDGET_MB");
  g_cap = cap ? (size_t)strtoull(cap, nullptr, 10) << 20 : 0;
  for (int pi = 0; pi < 3; pi++) {
    uint64_t p = HP[pi];
    for (int inv = 0; inv < 2; inv++) {
      uint64_t w = hroot(pi, 12);
      if (inv) w = hinv(w, p);
      std::vector<uint64_t> t(2048);
      uint64_t x = 1;
      for (int j = 0; j < 2048; j++) { t[j] = hmont(x, p); x = hmul(x, w, p); }
      if (cudaMalloc(&g_wloc[pi][inv], 2048 * 8) != cudaSuccess) return -1;
      if (cudaMemcpy(g_wloc[pi][inv], t.data(), 2048 * 8, cudaMemcpyHostToDevice) != cudaSuccess) return -1;
    }
  }
  uint64_t p0 = HP[0], p1 = HP[1], p2 = HP[2];
  u128 p01 = (u128)p0 * p1;
  g_crt.inv01R = hmont(hinv(p0 % p1, p1), p1);
  g_crt.p0m2R = hmont(p0 % p2, p2);
  g_crt.inv012R = hmont(hinv((uint64_t)(p01 % p2), p2), p2);
  g_crt.q0 = (uint64_t)p01; g_crt.q1 = (uint64_t)(p01 >> 64);
  g_init = true;
  return 0;
}
extern "C" void gpu_ntt_shutdown(void) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_init) return;
  cudaSetDevice(g_dev);
  cudaStreamSynchronize(g_s);
  ws_release();
  for (int pi = 0; pi < 3; pi++)
    for (int inv = 0; inv < 2; inv++) {
      cudaFree(g_wloc[pi][inv]); g_wloc[pi][inv] = nullptr;
      for (int n = 0; n < 47; n++) { if (g_tab[pi][inv][n].lo) cudaFree(g_tab[pi][inv][n].lo); g_tab[pi][inv][n] = Tab(); }
    }
  for (int i = 0; i < 4; i++) cudaEventDestroy(g_ev[i]);
  cudaEventDestroy(g_eb); cudaEventDestroy(g_ea);
  cudaStreamDestroy(g_c);
  cudaStreamDestroy(g_s);
  g_init = false;
}
extern "C" size_t gpu_ntt_vram_free(void) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_init) return 0;
  cudaSetDevice(g_dev);
  size_t fr = 0, tot = 0;
  if (cudaMemGetInfo(&fr, &tot) != cudaSuccess) return 0;
  return fr;
}
extern "C" size_t gpu_ntt_vram_total(void) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_init) return 0;
  cudaSetDevice(g_dev);
  size_t fr = 0, tot = 0;
  if (cudaMemGetInfo(&fr, &tot) != cudaSuccess) return 0;
  return tot;
}
extern "C" void gpu_ntt_stats(unsigned long *nmul, unsigned long *npre, double *t_total_s, double *t_h2d_s,
                              double *t_kern_s, double *t_d2h_s) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (nmul) *nmul = g_nmul;
  if (npre) *npre = g_npre;
  if (t_total_s) *t_total_s = g_tt;
  if (t_h2d_s) *t_h2d_s = g_th2d;
  if (t_kern_s) *t_kern_s = g_tk;
  if (t_d2h_s) *t_d2h_s = g_td2h;
}
extern "C" void gpu_ntt_reset_stats(void) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_nmul = g_npre = 0; g_tt = g_th2d = g_tk = g_td2h = 0;
}
extern "C" int gpu_ntt_prime_count(void) { return 3; }
extern "C" uint64_t gpu_ntt_prime(int pi) { return pi >= 0 && pi < 3 ? HP[pi] : 0; }

/* timing: events 0..3 = start, after H2D, after kernels, after D2H */
static void ev(int i) { cudaEventRecord(g_ev[i], g_s); }
static int finish_timing(void) {
  if (cudaStreamSynchronize(g_s) != cudaSuccess) return 0;
  float a = 0, b = 0, c = 0;
  cudaEventElapsedTime(&a, g_ev[0], g_ev[1]);
  cudaEventElapsedTime(&b, g_ev[1], g_ev[2]);
  cudaEventElapsedTime(&c, g_ev[2], g_ev[3]);
  g_th2d += a * 1e-3; g_tk += b * 1e-3; g_td2h += c * 1e-3; g_tt += (a + b + c) * 1e-3;
  return 1;
}
/* any failure: drop the cached workspace and clear a non-sticky error, so the next call starts clean */
static int fail(void) {
  cudaStreamSynchronize(g_s);
  cudaGetLastError();
  ws_release();
  return 0;
}

/* ------------------------------------------------------------------------------------------------ products */
struct gpu_precomp_s {
  size_t bn, an_max, bytes;
  unsigned n;                 /* L = 2^n */
  int in_vram;
  uint64_t *bh[3];            /* scaled transforms of b (device or pinned host) */
};

/* the shared back half of every product: residues in R[pi] for pi < 3 -> z (nl limbs, ncoef coefficients) */
static int crt_to_host(uint64_t *z, uint64_t *dz, uint64_t nl, uint64_t *const R[3], uint64_t ncoef) {
  const uint64_t ci[3] = {0, 0, 0};
  if (!crt_range(dz, nl, R[0], R[1], R[2], ncoef, ci, nullptr)) return 0;
  ev(2);
  CK(cudaMemcpyAsync(z, dz, nl * 8, cudaMemcpyDeviceToHost, g_s));
  ev(3);
  return 1;
}

static uint64_t scale_LR2(int pi, unsigned n) {      /* L^-1 R^2 mod p: mmul(x, .) = x L^-1 R */
  uint64_t p = HP[pi];
  return hmont(hmont(hinv(((uint64_t)1 << n) % p, p), p), p);
}

/* z = a b. Copies run on g_c: the smaller operand b first, then a while b's three transforms run (when VRAM holds
 * a transform of b per prime); then per prime a's fused transform/product/inverse; then the CRT. The timing split
 * is along the critical path: h2d = until a is on the device, kern = the rest of the compute, d2h = the result. */
static int mul_impl(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  const size_t zn = an + bn, zl = zn - 1;
  const unsigned n = clog2(zl) < 1 ? 1 : clog2(zl);
  const uint64_t L = (uint64_t)1 << n;
  const bool sq = a == b && an == bn;
  if (!sq && bn > an) { const uint64_t *t = a; a = b; b = t; size_t tn = an; an = bn; bn = tn; }
  /* residues of primes 0, 1 kept compact (zl words; z overwrites prime 0's in place), prime 2's stay in X */
  const size_t base = (an + (sq ? 0 : bn) + 2 * zn + zn / 4) * 8 + ((size_t)64 << 20), budget = vram_budget();
  if (base + (sq ? 1 : 2) * L * 8 > budget) return 0;
  const bool ovl = !sq && base + 4 * L * 8 <= budget;
  uint64_t *dA = (uint64_t *)ws(WS_A, an * 8), *dB = sq ? dA : (uint64_t *)ws(WS_B, bn * 8);
  uint64_t *R[3] = {(uint64_t *)ws(WS_R0, zn * 8), (uint64_t *)ws(WS_R1, zn * 8), (uint64_t *)ws(WS_R2, L * 8)};
  uint64_t *Y[3] = {nullptr, nullptr, nullptr};
  if (!sq) {
    Y[0] = (uint64_t *)ws(WS_Y, L * 8);
    Y[1] = ovl ? (uint64_t *)ws(WS_Y1, L * 8) : Y[0];
    Y[2] = ovl ? (uint64_t *)ws(WS_Y2, L * 8) : Y[0];
    if (!Y[0] || !Y[1] || !Y[2]) return 0;
  }
  if (!dA || !dB || !R[0] || !R[1] || !R[2]) return 0;
  ev(0);
  CK(cudaStreamWaitEvent(g_c, g_ev[0], 0));
  /* host order matters: a copy from pageable memory returns only once staged, so b's transforms are queued
   * before a's copy is issued */
  if (!sq) {
    CK(cudaMemcpyAsync(dB, b, bn * 8, cudaMemcpyHostToDevice, g_c));
    CK(cudaEventRecord(g_eb, g_c));
    CK(cudaStreamWaitEvent(g_s, g_eb, 0));
  }
  for (int pi = 0; pi < 3; pi++) {                       /* b: reduced and scaled by L^-1 inside its first pass */
    if (sq || (!ovl && pi > 0)) break;
    NttOpt o;
    o.src = dB; o.srclen = bn; o.sc = scale_LR2(pi, n);
    if (!ntt(pi, false, Y[pi], n, 1, 0, n, o)) return 0;
  }
  CK(cudaMemcpyAsync(dA, a, an * 8, cudaMemcpyHostToDevice, g_c));
  CK(cudaEventRecord(g_ev[1], g_c));
  CK(cudaEventRecord(g_ea, g_c));
  CK(cudaStreamWaitEvent(g_s, g_ea, 0));
  for (int pi = 0; pi < 3; pi++) {
    const uint64_t sc = scale_LR2(pi, n);
    NttOpt o;
    if (!sq && !ovl && pi > 0) {
      o.src = dB; o.srclen = bn; o.sc = sc;
      if (!ntt(pi, false, Y[pi], n, 1, 0, n, o)) return 0;
      o = NttOpt();
    }
    if (sq) o.ysc = sc; else o.Y = Y[pi];
    o.src = dA; o.srclen = an; o.conv = true;
    if (pi < 2) { o.dst = R[pi]; o.dstlen = zl; }
    if (!ntt(pi, false, R[2], n, 1, 0, n, o)) return 0;
  }
  return crt_to_host(z, R[0], zn, R, zl) && finish_timing();
}

extern "C" int gpu_ntt_mul(uint64_t *z, const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  if (!z || (an && !a) || (bn && !b)) return 0;
  if (an == 0 || bn == 0) { if (an + bn) memset(z, 0, (an + bn) * 8); return 1; }
  if ((an < bn ? an : bn) >= ((size_t)1 << 62) || an + bn - 1 > ((size_t)1 << 42)) return 0;
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  int ok = mul_impl(z, a, an, b, bn);
  if (!ok) return fail();
  g_nmul++;
  return 1;
}

extern "C" gpu_precomp_t *gpu_precomp_init(const uint64_t *b, size_t bn, size_t an_max, int keep_on_gpu) {
  if (!b || bn == 0) return nullptr;
  if (an_max == 0) an_max = 1;
  const size_t zl = an_max + bn - 1;
  if (zl > ((size_t)1 << 42)) return nullptr;
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return nullptr;
  const unsigned n = clog2(zl) < 1 ? 1 : clog2(zl);
  const uint64_t L = (uint64_t)1 << n;
  gpu_precomp_t *P = (gpu_precomp_t *)calloc(1, sizeof *P);
  if (!P) return nullptr;
  P->bn = bn; P->an_max = an_max; P->n = n; P->bytes = (size_t)3 * L * 8;
  const size_t work = (bn + L) * 8 + ((size_t)64 << 20);
  bool vram = keep_on_gpu && P->bytes + work <= vram_budget();
  if (vram) {
    size_t fr = 0, tot = 0;
    if (cudaMemGetInfo(&fr, &tot) == cudaSuccess && fr < P->bytes + work) ws_release();   /* room from the cache */
    for (int pi = 0; pi < 3 && vram; pi++)
      if (cudaMalloc(&P->bh[pi], L * 8) != cudaSuccess) { cudaGetLastError(); vram = false; }
    if (!vram) for (int pi = 0; pi < 3; pi++) { if (P->bh[pi]) cudaFree(P->bh[pi]); P->bh[pi] = nullptr; }
  }
  if (!vram) {
    for (int pi = 0; pi < 3; pi++)
      if (cudaMallocHost(&P->bh[pi], L * 8) != cudaSuccess) {
        cudaGetLastError();
        for (int q = 0; q < 3; q++) if (P->bh[q]) cudaFreeHost(P->bh[q]);
        free(P); return nullptr;
      }
  }
  P->in_vram = vram;
  int ok = 1;
  uint64_t *dB = (uint64_t *)ws(WS_B, bn * 8), *X = vram ? nullptr : (uint64_t *)ws(WS_Y, L * 8);
  if (!dB || (!vram && !X)) ok = 0;
  if (ok) {
    ev(0);
    ok = cudaMemcpyAsync(dB, b, bn * 8, cudaMemcpyHostToDevice, g_s) == cudaSuccess;
    ev(1);
  }
  for (int pi = 0; ok && pi < 3; pi++) {
    uint64_t *D = vram ? P->bh[pi] : X;
    NttOpt o;
    o.src = dB; o.srclen = bn; o.sc = scale_LR2(pi, n);
    ok = ntt(pi, false, D, n, 1, 0, n, o);
    if (ok && !vram) ok = cudaMemcpyAsync(P->bh[pi], D, L * 8, cudaMemcpyDeviceToHost, g_s) == cudaSuccess;
  }
  if (ok) { ev(2); ev(3); ok = finish_timing(); }
  if (!ok) {
    fail();
    for (int pi = 0; pi < 3; pi++) { if (P->bh[pi]) { if (vram) cudaFree(P->bh[pi]); else cudaFreeHost(P->bh[pi]); } }
    free(P); return nullptr;
  }
  g_npre++;
  return P;
}
extern "C" void gpu_precomp_free(gpu_precomp_t *P) {
  if (!P) return;
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_init) cudaSetDevice(g_dev);
  for (int pi = 0; pi < 3; pi++)
    if (P->bh[pi]) { if (P->in_vram) cudaFree(P->bh[pi]); else cudaFreeHost(P->bh[pi]); }
  free(P);
}
extern "C" size_t gpu_precomp_bytes(const gpu_precomp_t *P) { return P ? P->bytes : 0; }
extern "C" int gpu_precomp_in_vram(const gpu_precomp_t *P) { return P ? P->in_vram : 0; }
extern "C" size_t gpu_precomp_bn(const gpu_precomp_t *P) { return P ? P->bn : 0; }

/* the product with a cached transform; A is either one host operand or ns host addends summed coefficient-wise */
static int pre_impl(uint64_t *z, size_t zn, size_t acoef, const uint64_t *const *sp, const size_t *sl, int ns,
                    const gpu_precomp_t *P) {
  const unsigned n = P->n;
  const uint64_t L = (uint64_t)1 << n;
  const size_t zl = acoef + P->bn - 1;
  size_t tot = 0;
  for (int i = 0; i < ns; i++) tot += sl[i];
  size_t need = (tot + (P->in_vram ? 1 : 2) * L + 2 * zn + zn / 4 + 3 * (size_t)ns) * 8 + ((size_t)64 << 20);
  if (need > vram_budget()) return 0;
  uint64_t *dS = (uint64_t *)ws(WS_A, tot * 8), *Y = P->in_vram ? nullptr : (uint64_t *)ws(WS_Y, L * 8);
  uint64_t *R[3] = {(uint64_t *)ws(WS_R0, zn * 8), (uint64_t *)ws(WS_R1, zn * 8), (uint64_t *)ws(WS_R2, L * 8)};
  uint64_t *dP = (uint64_t *)ws(WS_P, 2 * (size_t)ns * 8);
  if (!dS || (!P->in_vram && !Y) || !R[0] || !R[1] || !R[2] || !dP) return 0;
  std::vector<uint64_t> meta(2 * (size_t)ns);
  ev(0);
  size_t off = 0;
  for (int i = 0; i < ns; i++) {
    meta[i] = off; meta[ns + i] = sl[i];
    if (sl[i]) CK(cudaMemcpyAsync(dS + off, sp[i], sl[i] * 8, cudaMemcpyHostToDevice, g_s));
    off += sl[i];
  }
  if (ns > 1) CK(cudaMemcpyAsync(dP, meta.data(), 2 * (size_t)ns * 8, cudaMemcpyHostToDevice, g_s));
  ev(1);
  const unsigned g = grid_for(L);
  for (int pi = 0; pi < 3; pi++) {
    uint64_t *X = R[2];
    NttOpt o;
    if (pi < 2) { o.dst = R[pi]; o.dstlen = zl; }
    if (ns == 1) { o.src = dS; o.srclen = sl[0]; }
    else PI_LAUNCH(pi, k_prep_sum, g, X, L, dS, dP, dP + ns, ns, (uint64_t)0);
    const uint64_t *bh = P->bh[pi];
    if (!P->in_vram) {
      CK(cudaMemcpyAsync(Y, bh, L * 8, cudaMemcpyHostToDevice, g_s));
      bh = Y;
    }
    o.conv = true; o.Y = bh;
    if (!ntt(pi, false, X, n, 1, 0, n, o)) return 0;
  }
  return crt_to_host(z, R[0], zn, R, zl) && finish_timing();
}

extern "C" int gpu_mul_precomp(uint64_t *z, const uint64_t *a, size_t an, const gpu_precomp_t *P) {
  if (!z || !P || an > P->an_max || (an && !a)) return 0;
  if (an == 0) { memset(z, 0, P->bn * 8); return 1; }
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  const uint64_t *sp[1] = {a};
  const size_t sl[1] = {an};
  int ok = pre_impl(z, an + P->bn, an, sp, sl, 1, P);
  if (!ok) return fail();
  g_nmul++;
  return 1;
}

extern "C" int gpu_mul_precomp_sum(uint64_t *z, size_t *zn_out, const uint64_t *const *sp, const size_t *sl, int ns,
                                   const gpu_precomp_t *P) {
  if (!z || !zn_out || !P || ns < 1 || !sp || !sl) return 0;
  std::vector<const uint64_t *> vp;
  std::vector<size_t> vl;
  size_t ms = 0;
  for (int i = 0; i < ns; i++) {                       /* drop high zero limbs and empty addends */
    size_t m = sl[i];
    while (m && !sp[i][m - 1]) m--;
    if (!m) continue;
    vp.push_back(sp[i]); vl.push_back(m);
    if (m > ms) ms = m;
  }
  if (ms == 0) { *zn_out = 0; return 1; }
  if (ms > P->an_max) return 0;
  const size_t zw = ms + P->bn + 1;                    /* the sum < ns 2^(64 ms): the product fits in zw limbs */
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  int ok = pre_impl(z, zw, ms, vp.data(), vl.data(), (int)vp.size(), P);
  if (!ok) return fail();
  size_t zn = zw;
  while (zn && !z[zn - 1]) zn--;
  *zn_out = zn;
  g_nmul++;
  return 1;
}

/* ------------------------------------------------------------------------------------------------ Bailey */
/* full in-VRAM truncated inverse on a column chunk D (R' = 2^lr rows x ld columns, rows [k, R') zero): rows [0, k)
 * hold the first k bit-reversed outputs on entry and the exact column polynomials on exit */
template <int PI>
static int itft_cols(uint64_t *D, uint64_t ld, unsigned lr, uint64_t k) {
  struct Lv { uint64_t o, n, k; bool big; };
  std::vector<Lv> stk;
  const uint64_t p = Pr<PI>::p;
  Tab *Tf = tab(PI, 0, lr), *Ti = tab(PI, 1, lr);
  if (!Tf || !Ti) return 0;
  const Tw tf{Tf->lo, Tf->hi, Tf->h}, ti{Ti->lo, Ti->hi, Ti->h};
  const unsigned logld = clog2(ld);
  uint64_t o = 0, n = (uint64_t)1 << lr;
  while (k) {
    const unsigned ln = clog2(n);
    if (k == n) {
      if (!ntt_t<PI>(true, D + o * ld, ln, 1, logld, lr)) return 0;
      k_scale<PI><<<grid_for(n * ld), 256, 0, g_s>>>(D + o * ld, n * ld, hmont(hinv(n % p, p), p));
      break;
    }
    const uint64_t h = n / 2;
    const uint32_t tsh = lr - ln;              /* w_n^i = w_{R'}^(i << tsh) */
    if (k >= h) {
      if (!ntt_t<PI>(true, D + o * ld, ln - 1, 1, logld, lr)) return 0;
      const uint64_t usc = hmont(hinv(h % p, p), p);
      if (h > k - h) k_itft_v<PI><<<grid_for((h - (k - h)) * ld), 256, 0, g_s>>>(D, ld, o, h, k - h, usc, tf, tsh);
      stk.push_back({o, n, k, true});
      o += h; n = h; k -= h;
    } else {
      k_itft_fold<PI><<<grid_for((h - k) * ld), 256, 0, g_s>>>(D, ld, o, h, k, 1);
      stk.push_back({o, n, k, false});
      n = h;
    }
  }
  for (size_t q = stk.size(); q-- > 0;) {
    const Lv &v = stk[q];
    const uint64_t h = v.n / 2;
    if (v.big) {
      const uint64_t usc = hmont(hinv(h % p, p), p);
      k_itft_comb<PI><<<grid_for(h * ld), 256, 0, g_s>>>(D, ld, v.o, h, usc, ti, lr - clog2(v.n));
    } else {
      k_itft_fold<PI><<<grid_for(h * ld), 256, 0, g_s>>>(D, ld, v.o, h, 0, -1);
    }
  }
  return cudaGetLastError() == cudaSuccess;
}
static int itft(int pi, uint64_t *D, uint64_t ld, unsigned lr, uint64_t k) {
  switch (pi) {
    case 0: return itft_cols<0>(D, ld, lr, k);
    case 1: return itft_cols<1>(D, ld, lr, k);
    default: return itft_cols<2>(D, ld, lr, k);
  }
}
static unsigned largest_pow2_le(uint64_t x) { unsigned l = 0; while (((uint64_t)2 << l) <= x) l++; return l; }

static int bailey_fwd_impl(uint64_t *h, size_t l1, size_t l2, size_t Rx, size_t Rout, int pi) {
  const uint64_t C = (uint64_t)1 << l2;
  const unsigned lr = clog2(Rout);
  const uint64_t Rp = (uint64_t)1 << lr;
  const uint64_t Rrows = Rx > Rp ? (Rx + Rp - 1) / Rp * Rp : Rp;   /* chunk rows incl. fold room */
  const size_t budget = vram_budget();
  Tab *Tw_ = tab(pi, 0, (unsigned)(l1 + l2));
  if (!Tw_) return 0;
  const Tw tw{Tw_->lo, Tw_->hi, Tw_->h};
  ev(0); ev(1);
  if (Rrows * C * 8 + ((size_t)64 << 20) <= budget) {          /* everything on the device */
    uint64_t *D = (uint64_t *)ws(WS_R0, Rrows * C * 8);
    if (!D) return 0;
    CK(cudaMemcpyAsync(D, h, Rx * C * 8, cudaMemcpyHostToDevice, g_s));
    if (Rrows > Rx) CK(cudaMemsetAsync(D + Rx * C, 0, (Rrows - Rx) * C * 8, g_s));
    if (Rx > Rp) PI_LAUNCH(pi, k_fold, grid_for(Rp * C), D, C, Rp, (uint64_t)Rx);
    else PI_LAUNCH(pi, k_reduce, grid_for(Rx * C), D, Rx * C);
    if (!ntt(pi, false, D, lr, 1, (unsigned)l2, lr)) return 0;
    PI_LAUNCH(pi, k_twist, grid_for(Rout * C), D, C, (uint64_t)Rout, (uint32_t)l2, (uint64_t)0, (uint64_t)0, (uint32_t)l1, tw);
    if (!ntt(pi, false, D, (unsigned)l2, Rout, 0, (unsigned)l2)) return 0;
    CK(cudaMemcpyAsync(h, D, Rout * C * 8, cudaMemcpyDeviceToHost, g_s));
  } else {                                                       /* column chunks, then row chunks */
    const uint64_t per = (budget - ((size_t)64 << 20)) / 8 / Rrows;
    if (per < 8) return 0;
    const unsigned lcb = largest_pow2_le(per < C ? per : C);
    const uint64_t Cb = (uint64_t)1 << lcb;
    uint64_t *D = (uint64_t *)ws(WS_R0, Rrows * Cb * 8);
    if (!D) return 0;
    for (uint64_t m0 = 0; m0 < C; m0 += Cb) {
      CK(cudaMemcpy2DAsync(D, Cb * 8, h + m0, C * 8, Cb * 8, Rx, cudaMemcpyHostToDevice, g_s));
      if (Rrows > Rx) CK(cudaMemsetAsync(D + Rx * Cb, 0, (Rrows - Rx) * Cb * 8, g_s));
      if (Rx > Rp) PI_LAUNCH(pi, k_fold, grid_for(Rp * Cb), D, Cb, Rp, (uint64_t)Rx);
      else PI_LAUNCH(pi, k_reduce, grid_for(Rx * Cb), D, Rx * Cb);
      if (!ntt(pi, false, D, lr, 1, lcb, lr)) return 0;
      PI_LAUNCH(pi, k_twist, grid_for(Rout * Cb), D, Cb, (uint64_t)Rout, lcb, m0, (uint64_t)0, (uint32_t)l1, tw);
      CK(cudaMemcpy2DAsync(h + m0, C * 8, D, Cb * 8, Cb * 8, Rout, cudaMemcpyDeviceToHost, g_s));
    }
    const uint64_t Rb = (budget - ((size_t)64 << 20)) / 8 / C;
    if (Rb < 1) return 0;
    D = (uint64_t *)ws(WS_R0, (Rb < Rout ? Rb : Rout) * C * 8);
    if (!D) return 0;
    for (uint64_t s0 = 0; s0 < Rout; s0 += Rb) {
      const uint64_t nr = Rout - s0 < Rb ? Rout - s0 : Rb;
      CK(cudaMemcpyAsync(D, h + s0 * C, nr * C * 8, cudaMemcpyHostToDevice, g_s));
      if (!ntt(pi, false, D, (unsigned)l2, nr, 0, (unsigned)l2)) return 0;
      CK(cudaMemcpyAsync(h + s0 * C, D, nr * C * 8, cudaMemcpyDeviceToHost, g_s));
    }
  }
  ev(2); ev(3);
  return finish_timing();
}

static int bailey_inv_impl(uint64_t *ha, const uint64_t *hb, size_t l1, size_t l2, size_t Rout, int pi) {
  const uint64_t C = (uint64_t)1 << l2, p = HP[pi];
  const unsigned lr = clog2(Rout);
  const uint64_t Rp = (uint64_t)1 << lr;
  const size_t budget = vram_budget();
  Tab *Ti_ = tab(pi, 1, (unsigned)(l1 + l2));
  if (!Ti_) return 0;
  const Tw ti{Ti_->lo, Ti_->hi, Ti_->h};
  const uint64_t sc = hmont(hmont(hinv(C % p, p), p), p);     /* C^-1 R^2: undoes the unscaled row inverse */
  ev(0); ev(1);
  if ((Rp + Rout) * C * 8 + ((size_t)64 << 20) <= budget) {
    uint64_t *D = (uint64_t *)ws(WS_R0, Rp * C * 8), *B = (uint64_t *)ws(WS_R1, Rout * C * 8);
    if (!D || !B) return 0;
    CK(cudaMemcpyAsync(D, ha, Rout * C * 8, cudaMemcpyHostToDevice, g_s));
    CK(cudaMemcpyAsync(B, hb, Rout * C * 8, cudaMemcpyHostToDevice, g_s));
    PI_LAUNCH(pi, k_pw, grid_for(Rout * C), D, B, Rout * C, sc, 1);
    if (!ntt(pi, true, D, (unsigned)l2, Rout, 0, (unsigned)l2)) return 0;
    PI_LAUNCH(pi, k_twist, grid_for(Rout * C), D, C, (uint64_t)Rout, (uint32_t)l2, (uint64_t)0, (uint64_t)0, (uint32_t)l1, ti);
    if (Rp > Rout) CK(cudaMemsetAsync(D + Rout * C, 0, (Rp - Rout) * C * 8, g_s));
    if (!itft(pi, D, C, lr, Rout)) return 0;
    CK(cudaMemcpyAsync(ha, D, Rout * C * 8, cudaMemcpyDeviceToHost, g_s));
  } else {
    const uint64_t Rb = (budget - ((size_t)64 << 20)) / 16 / C;
    if (Rb < 1) return 0;
    const uint64_t rb = Rb < Rout ? Rb : Rout;
    uint64_t *D = (uint64_t *)ws(WS_R0, rb * C * 8), *B = (uint64_t *)ws(WS_R1, rb * C * 8);
    if (!D || !B) return 0;
    for (uint64_t s0 = 0; s0 < Rout; s0 += rb) {
      const uint64_t nr = Rout - s0 < rb ? Rout - s0 : rb;
      CK(cudaMemcpyAsync(D, ha + s0 * C, nr * C * 8, cudaMemcpyHostToDevice, g_s));
      CK(cudaMemcpyAsync(B, hb + s0 * C, nr * C * 8, cudaMemcpyHostToDevice, g_s));
      PI_LAUNCH(pi, k_pw, grid_for(nr * C), D, B, nr * C, sc, 1);
      if (!ntt(pi, true, D, (unsigned)l2, nr, 0, (unsigned)l2)) return 0;
      PI_LAUNCH(pi, k_twist, grid_for(nr * C), D, C, nr, (uint32_t)l2, (uint64_t)0, s0, (uint32_t)l1, ti);
      CK(cudaMemcpyAsync(ha + s0 * C, D, nr * C * 8, cudaMemcpyDeviceToHost, g_s));
    }
    const uint64_t per = (budget - ((size_t)64 << 20)) / 8 / Rp;
    if (per < 8) return 0;
    const unsigned lcb = largest_pow2_le(per < C ? per : C);
    const uint64_t Cb = (uint64_t)1 << lcb;
    D = (uint64_t *)ws(WS_R0, Rp * Cb * 8);
    if (!D) return 0;
    for (uint64_t m0 = 0; m0 < C; m0 += Cb) {
      CK(cudaMemcpy2DAsync(D, Cb * 8, ha + m0, C * 8, Cb * 8, Rout, cudaMemcpyHostToDevice, g_s));
      if (Rp > Rout) CK(cudaMemsetAsync(D + Rout * Cb, 0, (Rp - Rout) * Cb * 8, g_s));
      if (!itft(pi, D, Cb, lr, Rout)) return 0;
      CK(cudaMemcpy2DAsync(ha + m0, C * 8, D, Cb * 8, Cb * 8, Rout, cudaMemcpyDeviceToHost, g_s));
    }
  }
  ev(2); ev(3);
  return finish_timing();
}

static int bailey_shape_ok(size_t l1, size_t l2, int pi) {
  return pi >= 0 && pi < 3 && l2 >= 3 && l1 <= 31 && l2 <= 40 && l1 + l2 <= HV2[pi];
}
extern "C" int gpu_bailey_fwd(uint64_t *h_buf, size_t l1, size_t l2, size_t Rx, size_t Rout, int pi) {
  if (!h_buf || !bailey_shape_ok(l1, l2, pi) || Rx > ((size_t)1 << l1) || Rout > ((size_t)1 << l1)) return 0;
  if (Rout == 0) return 1;
  if (Rx == 0) { memset(h_buf, 0, Rout * ((size_t)1 << l2) * 8); return 1; }
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  if (!bailey_fwd_impl(h_buf, l1, l2, Rx, Rout, pi)) return fail();
  g_npre++;
  return 1;
}
extern "C" int gpu_bailey_mul_inv(uint64_t *h_a, const uint64_t *h_bhat, size_t l1, size_t l2, size_t Rout, int pi) {
  if (!h_a || !h_bhat || !bailey_shape_ok(l1, l2, pi) || Rout > ((size_t)1 << l1)) return 0;
  if (Rout == 0) return 1;
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  if (!bailey_inv_impl(h_a, h_bhat, l1, l2, Rout, pi)) return fail();
  g_nmul++;
  return 1;
}

static int crt3_impl(uint64_t *hz, size_t zn, const uint64_t *r0, const uint64_t *r1, const uint64_t *r2, size_t len) {
  const size_t nc = len < zn ? len : zn;
  const size_t budget = vram_budget();
  /* per limb of a range: 3 residues + z + ~2 words of carry state */
  uint64_t rl = (budget > ((size_t)64 << 20) ? budget - ((size_t)64 << 20) : 0) / 48;
  if (rl >= zn) rl = zn;
  else rl = rl / CRT_BL * CRT_BL;
  if (rl == 0) return 0;
  uint64_t *d[3] = {(uint64_t *)ws(WS_R0, rl * 8), (uint64_t *)ws(WS_R1, rl * 8), (uint64_t *)ws(WS_R2, rl * 8)};
  uint64_t *dz = (uint64_t *)ws(WS_Y, rl * 8);
  if (!d[0] || !d[1] || !d[2] || !dz) return 0;
  const uint64_t *src[3] = {r0, r1, r2};
  uint64_t ci[3] = {0, 0, 0};
  ev(0); ev(1);
  for (size_t a = 0; a < zn; a += rl) {
    const size_t nl = zn - a < rl ? zn - a : rl;
    const size_t ncr = nc > a ? (nc - a < nl ? nc - a : nl) : 0;
    for (int i = 0; i < 3; i++)
      if (ncr) CK(cudaMemcpyAsync(d[i], src[i] + a, ncr * 8, cudaMemcpyHostToDevice, g_s));
    uint64_t co[3];
    const bool more = a + nl < zn;
    if (!crt_range(dz, nl, d[0], d[1], d[2], ncr, ci, more ? co : nullptr)) return 0;
    CK(cudaMemcpyAsync(hz + a, dz, nl * 8, cudaMemcpyDeviceToHost, g_s));
    if (more) { ci[0] = co[0]; ci[1] = co[1]; ci[2] = co[2]; }
  }
  ev(2); ev(3);
  return finish_timing();
}
extern "C" int gpu_crt3_carry(uint64_t *h_z, size_t zn, const uint64_t *r0, const uint64_t *r1, const uint64_t *r2,
                              size_t len) {
  if (zn == 0) return 1;
  if (!h_z || (len && (!r0 || !r1 || !r2))) return 0;
  std::lock_guard<std::mutex> lk(g_mu);
  if (!begin_op()) return 0;
  if (!crt3_impl(h_z, zn, r0, r1, r2, len)) return fail();
  return 1;
}

/* ------------------------------------------------------------------------------------------------ pinned memory */
extern "C" void *gpu_pinned_alloc(size_t bytes) {
  if (bytes == 0) bytes = 1;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_init && cudaSetDevice(g_dev) == cudaSuccess) {
      void *p = nullptr;
      if (cudaMallocHost(&p, bytes) == cudaSuccess) return p;
      cudaGetLastError();
    }
  }
  return aligned_alloc(4096, (bytes + 4095) & ~(size_t)4095);
}
extern "C" void gpu_pinned_free(void *p) {
  if (!p) return;
  cudaPointerAttributes at;
  if (cudaPointerGetAttributes(&at, p) == cudaSuccess && at.type == cudaMemoryTypeHost) { cudaFreeHost(p); return; }
  cudaGetLastError();
  free(p);
}
