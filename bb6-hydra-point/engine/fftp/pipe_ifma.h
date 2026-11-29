/* pipe_ifma.h: AVX-512 IFMA leaf (k=52 zero-shift, 32KB L1D HIT13) & pre-shifted-P ZMM pmul/pmullo
 * for Intel Emerald Rapids / Granite Rapids / AMD Zen 4/5.
 * Included from fftp/pipe.c under #ifdef __AVX512IFMA__.
 * Bit-exact against ll2_A and GMP mpn_mul for all inputs including all-ones and zeros.
 */
#ifndef PIPE_IFMA_H
#define PIPE_IFMA_H
#ifdef __AVX512IFMA__

#include <immintrin.h>

typedef unsigned __int128 ifma_u128;

static inline void ifma_to_r52_16(uint64_t *d, const mp_limb_t *s) {
  const uint64_t M = (1ULL << 52) - 1;
  d[0]  =  s[0] & M;
  d[1]  = ((s[0] >> 52) | (s[1] << 12)) & M;
  d[2]  = ((s[1] >> 40) | (s[2] << 24)) & M;
  d[3]  = ((s[2] >> 28) | (s[3] << 36)) & M;
  d[4]  = ((s[3] >> 16) | (s[4] << 48)) & M;
  d[5]  =  (s[4] >> 4)  & M;
  d[6]  = ((s[4] >> 56) | (s[5] << 8))  & M;
  d[7]  = ((s[5] >> 44) | (s[6] << 20)) & M;
  d[8]  = ((s[6] >> 32) | (s[7] << 32)) & M;
  d[9]  = ((s[7] >> 20) | (s[8] << 44)) & M;
  d[10] =  (s[8] >> 8)  & M;
  d[11] = ((s[8] >> 60) | (s[9] << 4))  & M;
  d[12] = ((s[9] >> 48) | (s[10] << 16)) & M;
  d[13] = ((s[10] >> 36) | (s[11] << 28)) & M;
  d[14] = ((s[11] >> 24) | (s[12] << 40)) & M;
  d[15] =  (s[12] >> 12) & M;
  d[16] =  s[13] & M;
  d[17] = ((s[13] >> 52) | (s[14] << 12)) & M;
  d[18] = ((s[14] >> 40) | (s[15] << 24)) & M;
  d[19] =  (s[15] >> 28) & M;
  d[20] = d[21] = d[22] = d[23] = 0;
}

static inline void ifma_to_r52_gen(uint64_t *dst, int nl52, const mp_limb_t *src, int n64) {
  const uint64_t M = (1ULL << 52) - 1;
  int di = 0, si = 0;
  /* Unrolled 13 u64 -> 16 r52 blocks (exact 832 bits) */
  while (si + 13 <= n64 && di + 16 <= nl52) {
    const mp_limb_t *s = src + si; uint64_t *d = dst + di;
    d[0]  =  s[0] & M;
    d[1]  = ((s[0] >> 52) | (s[1] << 12)) & M;
    d[2]  = ((s[1] >> 40) | (s[2] << 24)) & M;
    d[3]  = ((s[2] >> 28) | (s[3] << 36)) & M;
    d[4]  = ((s[3] >> 16) | (s[4] << 48)) & M;
    d[5]  =  (s[4] >> 4)  & M;
    d[6]  = ((s[4] >> 56) | (s[5] << 8))  & M;
    d[7]  = ((s[5] >> 44) | (s[6] << 20)) & M;
    d[8]  = ((s[6] >> 32) | (s[7] << 32)) & M;
    d[9]  = ((s[7] >> 20) | (s[8] << 44)) & M;
    d[10] =  (s[8] >> 8)  & M;
    d[11] = ((s[8] >> 60) | (s[9] << 4))  & M;
    d[12] = ((s[9] >> 48) | (s[10] << 16)) & M;
    d[13] = ((s[10] >> 36) | (s[11] << 28)) & M;
    d[14] = ((s[11] >> 24) | (s[12] << 40)) & M;
    d[15] =  (s[12] >> 12) & M;
    si += 13; di += 16;
  }
  ifma_u128 acc = 0; int bits = 0;
  for (; di < nl52; di++) {
    while (bits < 52 && si < n64) { acc |= ((ifma_u128)src[si++]) << bits; bits += 64; }
    dst[di] = (uint64_t)acc & M;
    acc >>= 52; bits = bits >= 52 ? bits - 52 : 0;
  }
}

static inline void ifma_from_r52_gen(mp_limb_t *dst, int n64, const uint64_t *src, int nl52) {
  int di = 0, si = 0;
  while (di + 13 <= n64 && si + 16 <= nl52) {
    mp_limb_t *o = dst + di; const uint64_t *d = src + si;
    o[0]  =  d[0]        | (d[1] << 52);
    o[1]  = (d[1] >> 12) | (d[2] << 40);
    o[2]  = (d[2] >> 24) | (d[3] << 28);
    o[3]  = (d[3] >> 36) | (d[4] << 16);
    o[4]  = (d[4] >> 48) | (d[5] << 4)  | (d[6] << 56);
    o[5]  = (d[6] >> 8)  | (d[7] << 44);
    o[6]  = (d[7] >> 20) | (d[8] << 32);
    o[7]  = (d[8] >> 32) | (d[9] << 20);
    o[8]  = (d[9] >> 44) | (d[10] << 8) | (d[11] << 60);
    o[9]  = (d[11] >> 4) | (d[12] << 48);
    o[10] = (d[12] >> 16)| (d[13] << 36);
    o[11] = (d[13] >> 28)| (d[14] << 24);
    o[12] = (d[14] >> 40)| (d[15] << 12);
    di += 13; si += 16;
  }
  ifma_u128 acc = 0; int bits = 0;
  for (; si < nl52 && di < n64; si++) {
    acc |= ((ifma_u128)src[si]) << bits; bits += 52;
    if (bits >= 64) { dst[di++] = (mp_limb_t)acc; acc >>= 64; bits -= 64; }
  }
  while (di < n64) { dst[di++] = (mp_limb_t)acc; acc >>= 64; }
}

static uint64_t __attribute__((noinline)) ifma_fix_r52(uint64_t *a, int nv) {
  const uint64_t M52 = (1ULL << 52) - 1;
  uint64_t c = 0;
  for (int i = 0; i < nv * 8; i++) { uint64_t s = a[i] + c; a[i] = s & M52; c = s >> 52; }
  return c;
}

#define IFMA_SHL1(src, prev) _mm512_alignr_epi64((src), (prev), 7)
#define IFMA_SHR1(v, next)   _mm512_alignr_epi64((next), (v), 1)

/* Drop lane 0 of v[0] and multiply NV ZMMs in radix-2^52 by C0 + C1*2^52, adding h0 + h1*2^52.
 * Sliding-window fusion: keeps live ZMM count at NV + 8 (<= 16 for NV=8, zero stack spills!)
 * and writes v[0] on iteration j=0 so next-pass scalar q1 starts immediately. */
#define IFMA_DROP_MUL2(NV, v, vC0, vC1, h0, h1) do { \
  const __m512i vZ_ = _mm512_setzero_si512(); \
  const __m512i vM52_ = _mm512_set1_epi64((long long)((1ULL << 52) - 1)); \
  const __m512i vH12_ = _mm512_set1_epi64((long long)(~((1ULL << 52) - 1))); \
  __m512i v0_ = _mm512_maskz_mov_epi64(0xFE, (v)[0]); \
  __m512i lo_cur_ = _mm512_madd52lo_epu64(vZ_, v0_, (vC0)); \
  __m512i hi_prev_ = vZ_, c_prev_ = vZ_, or_ = vZ_; \
  __m512i vh_ = _mm512_set_epi64(0, 0, 0, 0, 0, 0, (long long)(h1), (long long)(h0)); \
  _Pragma("GCC unroll 8") \
  for (int j_ = 0; j_ < (NV); j_++) { \
    __m512i vj_ = (j_ == 0) ? v0_ : (v)[j_]; \
    __m512i lo_nxt_ = (j_ + 1 < (NV)) ? _mm512_madd52lo_epu64(vZ_, (v)[j_ + 1], (vC0)) : vZ_; \
    __m512i mid_ = _mm512_madd52lo_epu64(_mm512_madd52hi_epu64(vZ_, vj_, (vC0)), vj_, (vC1)); \
    __m512i hi_cur_ = _mm512_madd52hi_epu64(vZ_, vj_, (vC1)); \
    __m512i lo_sh_ = IFMA_SHR1(lo_cur_, lo_nxt_); \
    __m512i hi_sh_ = (j_ == 0) ? _mm512_add_epi64(IFMA_SHL1(hi_cur_, vZ_), vh_) : IFMA_SHL1(hi_cur_, hi_prev_); \
    __m512i sum_ = _mm512_add_epi64(_mm512_add_epi64(lo_sh_, mid_), hi_sh_); \
    __m512i c_cur_ = _mm512_srli_epi64(sum_, 52); \
    __m512i r_cur_ = _mm512_and_si512(sum_, vM52_); \
    __m512i out_ = _mm512_add_epi64(r_cur_, (j_ == 0) ? IFMA_SHL1(c_cur_, vZ_) : IFMA_SHL1(c_cur_, c_prev_)); \
    (v)[j_] = out_; \
    or_ = (j_ == 0) ? out_ : _mm512_or_si512(or_, out_); \
    lo_cur_ = lo_nxt_; hi_prev_ = hi_cur_; c_prev_ = c_cur_; \
  } \
  if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12_) != 0, 0)) { \
    uint64_t tmp_[8 * (NV)] __attribute__((aligned(64))); \
    _Pragma("GCC unroll 8") for (int j_ = 0; j_ < (NV); j_++) _mm512_store_si512(tmp_ + 8 * j_, (v)[j_]); \
    ifma_fix_r52(tmp_, (NV)); \
    _Pragma("GCC unroll 8") for (int j_ = 0; j_ < (NV); j_++) (v)[j_] = _mm512_load_si512(tmp_ + 8 * j_); \
  } \
} while (0)

/* Tail shift by TK bits + multiply by 3^TK (single-limb when TK <= 32, 2-limb when TK > 32) + add h */
#define IFMA_TAIL_MUL(NV, v, TK, h) do { \
  const uint64_t M52_ = (1ULL << 52) - 1; \
  const __m512i vZ_ = _mm512_setzero_si512(); \
  const __m512i vM52_ = _mm512_set1_epi64((long long)M52_); \
  const __m512i vH12_ = _mm512_set1_epi64((long long)~M52_); \
  const __m512i vMT_ = _mm512_set1_epi64((long long)((1ULL << (TK)) - 1)); \
  __m512i nx_[NV]; \
  for (int j_ = 0; j_ < (NV) - 1; j_++) nx_[j_] = IFMA_SHR1((v)[j_], (v)[j_ + 1]); \
  nx_[(NV) - 1] = IFMA_SHR1((v)[(NV) - 1], vZ_); \
  for (int j_ = 0; j_ < (NV); j_++) \
    (v)[j_] = _mm512_or_si512(_mm512_srli_epi64((v)[j_], (TK)), _mm512_slli_epi64(_mm512_and_si512(nx_[j_], vMT_), 52 - (TK))); \
  uint64_t h0_ = (uint64_t)(h) & M52_, h1_ = (uint64_t)((h) >> 52); \
  __m512i vh_ = _mm512_set_epi64(0, 0, 0, 0, 0, 0, (long long)h1_, (long long)h0_); \
  __m512i sum_[NV], c1_[NV], r1_[NV]; \
  if ((TK) <= 32) { \
    const __m512i vCT_ = _mm512_set1_epi64((long long)LL2_P3[(TK)]); \
    __m512i lo_[NV], hi_[NV]; \
    for (int j_ = 0; j_ < (NV); j_++) { lo_[j_] = _mm512_madd52lo_epu64(vZ_, (v)[j_], vCT_); hi_[j_] = _mm512_madd52hi_epu64(vZ_, (v)[j_], vCT_); } \
    sum_[0] = _mm512_add_epi64(_mm512_add_epi64(lo_[0], IFMA_SHL1(hi_[0], vZ_)), vh_); \
    for (int j_ = 1; j_ < (NV); j_++) sum_[j_] = _mm512_add_epi64(lo_[j_], IFMA_SHL1(hi_[j_], hi_[j_ - 1])); \
  } else { \
    ifma_u128 PT_ = LL2_P3[(TK)]; \
    const __m512i vCT0_ = _mm512_set1_epi64((long long)((uint64_t)PT_ & M52_)); \
    const __m512i vCT1_ = _mm512_set1_epi64((long long)((uint64_t)(PT_ >> 52))); \
    __m512i lo0_[NV], mid_[NV], hi1_[NV]; \
    for (int j_ = 0; j_ < (NV); j_++) { \
      lo0_[j_] = _mm512_madd52lo_epu64(vZ_, (v)[j_], vCT0_); \
      mid_[j_] = _mm512_madd52lo_epu64(_mm512_madd52hi_epu64(vZ_, (v)[j_], vCT0_), (v)[j_], vCT1_); \
      hi1_[j_] = _mm512_madd52hi_epu64(vZ_, (v)[j_], vCT1_); \
    } \
    sum_[0] = _mm512_add_epi64(_mm512_add_epi64(lo0_[0], IFMA_SHL1(mid_[0], vZ_)), _mm512_add_epi64(_mm512_alignr_epi64(hi1_[0], vZ_, 6), vh_)); \
    for (int j_ = 1; j_ < (NV); j_++) \
      sum_[j_] = _mm512_add_epi64(_mm512_add_epi64(lo0_[j_], IFMA_SHL1(mid_[j_], mid_[j_ - 1])), _mm512_alignr_epi64(hi1_[j_], hi1_[j_ - 1], 6)); \
  } \
  for (int j_ = 0; j_ < (NV); j_++) { c1_[j_] = _mm512_srli_epi64(sum_[j_], 52); r1_[j_] = _mm512_and_si512(sum_[j_], vM52_); } \
  (v)[0] = _mm512_add_epi64(r1_[0], IFMA_SHL1(c1_[0], vZ_)); \
  __m512i or_ = (v)[0]; \
  for (int j_ = 1; j_ < (NV); j_++) { (v)[j_] = _mm512_add_epi64(r1_[j_], IFMA_SHL1(c1_[j_], c1_[j_ - 1])); or_ = _mm512_or_si512(or_, (v)[j_]); } \
  if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12_) != 0, 0)) { \
    uint64_t tmp_[8 * (NV)] __attribute__((aligned(64))); \
    _Pragma("GCC unroll 8") for (int j_ = 0; j_ < (NV); j_++) _mm512_store_si512(tmp_ + 8 * j_, (v)[j_]); \
    ifma_fix_r52(tmp_, (NV)); \
    _Pragma("GCC unroll 8") for (int j_ = 0; j_ < (NV); j_++) (v)[j_] = _mm512_load_si512(tmp_ + 8 * j_); \
  } \
} while (0)

/* 4 rounds of b=13 using single 32 KB table HIT13 (fits 100% inside Intel 48 KB L1D!)
 * Also exports u3 and v3 so the next pass starts HIT13[(A + u3 + v3) & RM] immediately! */
static inline ifma_u128 ifma_rounds52_1t(const uint32_t *H13, uint64_t s, uint64_t hi, uint64_t *u3_out, uint32_t *v3_out) {
  const uint64_t RM = 8191ULL, RC = LL2_P3[13];
  uint64_t u = (hi * RC) & RM;
  { uint32_t v = H13[s]; uint64_t s_ = (u + v) & RM; uint64_t t_ = hi * RC + v; hi = t_ >> 13; u = (hi * RC) & RM; s = s_; }
  { uint32_t v = H13[s]; uint64_t s_ = (u + v) & RM; ifma_u128 t_ = (ifma_u128)hi * RC + v; hi = (uint64_t)(t_ >> 13); u = (hi * RC) & RM; s = s_; }
  { uint32_t v = H13[s]; uint64_t s_ = (u + v) & RM; ifma_u128 t_ = (ifma_u128)hi * RC + v; hi = (uint64_t)(t_ >> 13); u = (hi * RC) & RM; s = s_; }
  uint32_t v3 = H13[s];
  *u3_out = u; *v3_out = v3;
  return (ifma_u128)hi * RC + v3;
}

static inline ifma_u128 ifma_tail_h(const uint32_t *H13, uint64_t r, int k) {
  const uint64_t RM = 8191ULL, RC = LL2_P3[13];
  ifma_u128 x = r;
  while (k >= 13) { x = (x >> 13) * RC + H13[(uint32_t)x & RM]; k -= 13; }
  if (k > 0) x = (x >> k) * LL2_P3[k] + LL2_T[k][(uint32_t)x & ((1u << k) - 1)];
  return x;
}

/* c = 16 (1024 steps): 19 passes of 52 (6 at 3 ZMM + 13 at 4 ZMM) + tail 36 */
static void leaf16_ifma52(mp_limb_t *O, const mp_limb_t *X, int pn, const uint32_t *H13) {
  const uint64_t M52 = (1ULL << 52) - 1, RM = 8191ULL;
  const ifma_u128 P3_52 = (ifma_u128)LL2_P3[26] * (ifma_u128)LL2_P3[26];
  const uint64_t C0 = (uint64_t)P3_52 & M52, C1 = (uint64_t)(P3_52 >> 52);
  uint64_t buf[32] __attribute__((aligned(64)));
  ifma_to_r52_16(buf, X);
  __m512i v[4];
  v[0] = _mm512_load_si512(buf); v[1] = _mm512_load_si512(buf + 8);
  v[2] = _mm512_load_si512(buf + 16); v[3] = _mm512_setzero_si512();
  const __m512i vC0 = _mm512_set1_epi64((long long)C0);
  const __m512i vC1 = _mm512_set1_epi64((long long)C1);
  uint64_t u3 = 0; uint32_t v3 = 0;
  ifma_u128 h = ifma_rounds52_1t(H13, buf[0] & RM, buf[0] >> 13, &u3, &v3);
#pragma GCC unroll 6
  for (int pass = 0; pass < 6; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52;
    uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(3, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
#pragma GCC unroll 13
  for (int pass = 6; pass < 19; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52;
    uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t w_next = (A + h0) & M52;
    IFMA_DROP_MUL2(4, v, vC0, vC1, h0, h1);
    if (pass < 18) h = ifma_rounds52_1t(H13, s_next, w_next >> 13, &u3, &v3);
    else h = ifma_tail_h(H13, w_next & ((1ULL << 36) - 1), 36);
  }
  IFMA_TAIL_MUL(4, v, 36, h);
  for (int j = 0; j < 4; j++) _mm512_store_si512(buf + 8 * j, v[j]);
  ifma_from_r52_gen(O, pn, buf, 32);
}

/* c = 20 (1280 steps): 24 passes of 52 (11 at 4 ZMM + 13 at 5 ZMM) + tail 32 */
static void leaf20_ifma52(mp_limb_t *O, const mp_limb_t *X, int pn, const uint32_t *H13) {
  const uint64_t M52 = (1ULL << 52) - 1, RM = 8191ULL;
  const ifma_u128 P3_52 = (ifma_u128)LL2_P3[26] * (ifma_u128)LL2_P3[26];
  const uint64_t C0 = (uint64_t)P3_52 & M52, C1 = (uint64_t)(P3_52 >> 52);
  uint64_t buf[40] __attribute__((aligned(64)));
  ifma_to_r52_gen(buf, 32, X, 20);
  __m512i v[5];
  for (int j = 0; j < 4; j++) v[j] = _mm512_load_si512(buf + 8 * j);
  v[4] = _mm512_setzero_si512();
  const __m512i vC0 = _mm512_set1_epi64((long long)C0);
  const __m512i vC1 = _mm512_set1_epi64((long long)C1);
  uint64_t u3 = 0; uint32_t v3 = 0;
  ifma_u128 h = ifma_rounds52_1t(H13, buf[0] & RM, buf[0] >> 13, &u3, &v3);
  for (int pass = 0; pass < 11; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52;
    uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(4, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 11; pass < 24; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52;
    uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t w_next = (A + h0) & M52;
    IFMA_DROP_MUL2(5, v, vC0, vC1, h0, h1);
    if (pass < 23) h = ifma_rounds52_1t(H13, s_next, w_next >> 13, &u3, &v3);
    else h = ifma_tail_h(H13, w_next & ((1ULL << 32) - 1), 32);
  }
  IFMA_TAIL_MUL(5, v, 32, h);
  for (int j = 0; j < 5; j++) _mm512_store_si512(buf + 8 * j, v[j]);
  ifma_from_r52_gen(O, pn, buf, 40);
}

/* c = 24 (1536 steps): 29 passes of 52 (3 at 4 ZMM + 14 at 5 ZMM + 12 at 6 ZMM) + tail 28 */
static void leaf24_ifma52(mp_limb_t *O, const mp_limb_t *X, int pn, const uint32_t *H13) {
  const uint64_t M52 = (1ULL << 52) - 1, RM = 8191ULL;
  const ifma_u128 P3_52 = (ifma_u128)LL2_P3[26] * (ifma_u128)LL2_P3[26];
  const uint64_t C0 = (uint64_t)P3_52 & M52, C1 = (uint64_t)(P3_52 >> 52);
  uint64_t buf[48] __attribute__((aligned(64)));
  ifma_to_r52_gen(buf, 32, X, 24);
  __m512i v[6];
  for (int j = 0; j < 4; j++) v[j] = _mm512_load_si512(buf + 8 * j);
  v[4] = _mm512_setzero_si512(); v[5] = _mm512_setzero_si512();
  const __m512i vC0 = _mm512_set1_epi64((long long)C0);
  const __m512i vC1 = _mm512_set1_epi64((long long)C1);
  uint64_t u3 = 0; uint32_t v3 = 0;
  ifma_u128 h = ifma_rounds52_1t(H13, buf[0] & RM, buf[0] >> 13, &u3, &v3);
  for (int pass = 0; pass < 3; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(4, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 3; pass < 17; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(5, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 17; pass < 29; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t w_next = (A + h0) & M52;
    IFMA_DROP_MUL2(6, v, vC0, vC1, h0, h1);
    if (pass < 28) h = ifma_rounds52_1t(H13, s_next, w_next >> 13, &u3, &v3);
    else h = ifma_tail_h(H13, w_next & ((1ULL << 28) - 1), 28);
  }
  IFMA_TAIL_MUL(6, v, 28, h);
  for (int j = 0; j < 6; j++) _mm512_store_si512(buf + 8 * j, v[j]);
  ifma_from_r52_gen(O, pn, buf, 48);
}

/* c = 32 (2048 steps): 39 passes of 52 (1 at 5 ZMM + 13 at 6 ZMM + 13 at 7 ZMM + 12 at 8 ZMM) + tail 20 */
static void leaf32_ifma52(mp_limb_t *O, const mp_limb_t *X, int pn, const uint32_t *H13) {
  const uint64_t M52 = (1ULL << 52) - 1, RM = 8191ULL;
  const ifma_u128 P3_52 = (ifma_u128)LL2_P3[26] * (ifma_u128)LL2_P3[26];
  const uint64_t C0 = (uint64_t)P3_52 & M52, C1 = (uint64_t)(P3_52 >> 52);
  uint64_t buf[64] __attribute__((aligned(64)));
  ifma_to_r52_gen(buf, 40, X, 32);
  __m512i v[8];
  for (int j = 0; j < 5; j++) v[j] = _mm512_load_si512(buf + 8 * j);
  v[5] = v[6] = v[7] = _mm512_setzero_si512();
  const __m512i vC0 = _mm512_set1_epi64((long long)C0);
  const __m512i vC1 = _mm512_set1_epi64((long long)C1);
  uint64_t u3 = 0; uint32_t v3 = 0;
  ifma_u128 h = ifma_rounds52_1t(H13, buf[0] & RM, buf[0] >> 13, &u3, &v3);
  for (int pass = 0; pass < 1; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(5, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 1; pass < 14; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(6, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 14; pass < 27; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t hi_next = ((A + h0) & M52) >> 13;
    IFMA_DROP_MUL2(7, v, vC0, vC1, h0, h1);
    h = ifma_rounds52_1t(H13, s_next, hi_next, &u3, &v3);
  }
  for (int pass = 27; pass < 39; pass++) {
    uint64_t q1 = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1);
    uint64_t A = (q1 * C0) & M52; uint64_t s_next = (A + u3 + v3) & RM;
    uint64_t h0 = (uint64_t)h & M52, h1 = (uint64_t)(h >> 52);
    uint64_t w_next = (A + h0) & M52;
    IFMA_DROP_MUL2(8, v, vC0, vC1, h0, h1);
    if (pass < 38) h = ifma_rounds52_1t(H13, s_next, w_next >> 13, &u3, &v3);
    else h = ifma_tail_h(H13, w_next & ((1ULL << 20) - 1), 20);
  }
  IFMA_TAIL_MUL(8, v, 20, h);
  for (int j = 0; j < 8; j++) _mm512_store_si512(buf + 8 * j, v[j]);
  ifma_from_r52_gen(O, pn, buf, 64);
}

/* ---- Zen 5 leaves: the next pass's A one pass ahead, and the chunk's top limb folded in ----
 * Pass p holds x_p (ZMMs), h_p = H^52(x_p mod 2^52) and A_p = (digit1(x_p) C0) mod 2^52. The old pass read A_p from
 * lane 1 of the x_p its own DROP_MUL2 had just produced; here A_(p+1) is formed in scalar from lanes 1, 2 of x_p and h_p:
 *   x_(p+1) mod 2^104 = ((q1 + q2 2^52)(C0 + C1 2^52) + h0 + h1 2^52) mod 2^104,
 *   digit1(x_(p+1)) = (hi52(q1 C0) + q1 C1 + q2 C0 + h1 + carry(lo52(q1 C0) + h0)) mod 2^52, lo52(q1 C0) = A_p,
 * which gives the vector work two passes of slack. Measured on Zen 5 (EPYC 9R45, 4.5 GHz) that round trip was not the
 * limit: a pass is ~37 cycles of table rounds + junction at <= 4 ZMMs (4 dependent L1 loads, 5 cycles each) and ~42
 * cycles of IFMA/VALIGNQ port pressure at 8 ZMMs (both 2/cycle, sharing pipes, VALIGNQ zmm latency 5), so this gains
 * only 1-2%; the fold of v B (see leafc_v) removes stage 0's separate v P add. */
#define IFMA_PASS_A(NV, TK) do { \
  uint64_t h0_ = (uint64_t)h & M52, h1_ = (uint64_t)(h >> 52); \
  uint64_t sn_ = (A + u3 + v3) & RM; \
  uint64_t ws_ = A + h0_, wn_ = ws_ & M52; \
  uint64_t q1_ = (uint64_t)_mm_extract_epi64(_mm512_castsi512_si128(v[0]), 1); \
  uint64_t q2_ = (uint64_t)_mm_cvtsi128_si64(_mm512_extracti64x2_epi64(v[0], 1)); \
  ifma_u128 L_ = (ifma_u128)q1_ * C0; \
  uint64_t An_ = (((uint64_t)(L_ >> 52) + q1_ * C1 + q2_ * C0 + h1_ + (ws_ >> 52)) * C0) & M52; \
  IFMA_DROP_MUL2(NV, v, vC0, vC1, h0_, h1_); \
  if ((TK) == 0) h = ifma_rounds52_1t(H13, sn_, wn_ >> 13, &u3, &v3); \
  else h = ifma_tail_h(H13, wn_ & ((1ULL << ((TK) & 63)) - 1), (TK)); \
  A = An_; \
} while (0)
#define IFMA_LEAF_PRE(NB, NL52, NLOAD) \
  const uint64_t M52 = (1ULL << 52) - 1, RM = 8191ULL; (void)RM; \
  const ifma_u128 P3_52 = (ifma_u128)LL2_P3[26] * (ifma_u128)LL2_P3[26]; \
  const uint64_t C0 = (uint64_t)P3_52 & M52, C1 = (uint64_t)(P3_52 >> 52); \
  uint64_t buf[NB] __attribute__((aligned(64))); \
  memset(buf, 0, sizeof buf); \
  ifma_to_r52_gen(buf, NL52, X, c_); \
  buf[(64 * c_) / 52] |= (uint64_t)vtop << ((64 * c_) % 52);   /* + v B: H^(64c)(X + v B) = H^(64c)(X) + v P */ \
  __m512i v[NB / 8]; \
  for (int j = 0; j < NB / 8; j++) v[j] = j < (NLOAD) ? _mm512_load_si512(buf + 8 * j) : _mm512_setzero_si512(); \
  const __m512i vC0 = _mm512_set1_epi64((long long)C0); \
  const __m512i vC1 = _mm512_set1_epi64((long long)C1); \
  uint64_t u3 = 0; uint32_t v3 = 0; \
  ifma_u128 h = ifma_rounds52_1t(H13, buf[0] & RM, buf[0] >> 13, &u3, &v3); \
  uint64_t A = (buf[1] * C0) & M52;
#define IFMA_LEAF_POST(NB, NVF, TK) \
  IFMA_TAIL_MUL(NVF, v, TK, h); \
  for (int j = 0; j < (NVF); j++) _mm512_store_si512(buf + 8 * j, v[j]); \
  ifma_from_r52_gen(O, pn, buf, 8 * (NVF));
#ifndef IFMA_LEAF_UNROLL
#define IFMA_LEAF_UNROLL 1
#endif
#define IFMA_UNR_(x) _Pragma(#x)
#define IFMA_UNR(n) IFMA_UNR_(GCC unroll n)
/* vtop <= 3: the chunk's top limb, added as v B (all schedules keep >= 2 bits of room for it; c = 32's first pass
 * at 6 ZMMs for that) */
static void leaf16_ifma52a(mp_limb_t *O, const mp_limb_t *X, uint64_t vtop, int pn, const uint32_t *H13) {
  const int c_ = 16; IFMA_LEAF_PRE(32, 24, 3)
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 0; pass < 6; pass++) IFMA_PASS_A(3, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 6; pass < 18; pass++) IFMA_PASS_A(4, 0);
  IFMA_PASS_A(4, 36);
  IFMA_LEAF_POST(32, 4, 36)
}
static void leaf20_ifma52a(mp_limb_t *O, const mp_limb_t *X, uint64_t vtop, int pn, const uint32_t *H13) {
  const int c_ = 20; IFMA_LEAF_PRE(40, 32, 4)
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 0; pass < 11; pass++) IFMA_PASS_A(4, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 11; pass < 23; pass++) IFMA_PASS_A(5, 0);
  IFMA_PASS_A(5, 32);
  IFMA_LEAF_POST(40, 5, 32)
}
static void leaf24_ifma52a(mp_limb_t *O, const mp_limb_t *X, uint64_t vtop, int pn, const uint32_t *H13) {
  const int c_ = 24; IFMA_LEAF_PRE(48, 32, 4)
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 0; pass < 3; pass++) IFMA_PASS_A(4, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 3; pass < 17; pass++) IFMA_PASS_A(5, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 17; pass < 28; pass++) IFMA_PASS_A(6, 0);
  IFMA_PASS_A(6, 28);
  IFMA_LEAF_POST(48, 6, 28)
}
static void leaf32_ifma52a(mp_limb_t *O, const mp_limb_t *X, uint64_t vtop, int pn, const uint32_t *H13) {
  const int c_ = 32; IFMA_LEAF_PRE(64, 40, 5)
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 0; pass < 14; pass++) IFMA_PASS_A(6, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 14; pass < 27; pass++) IFMA_PASS_A(7, 0);
  IFMA_UNR(IFMA_LEAF_UNROLL) for (int pass = 27; pass < 38; pass++) IFMA_PASS_A(8, 0);
  IFMA_PASS_A(8, 20);
  IFMA_LEAF_POST(64, 8, 20)
}

/* ---- Pre-shifted-P ZMM-register-only IFMA pmul & pmullo ---- */
typedef struct {
  uint64_t P_sh[9][72] __attribute__((aligned(64))); /* P shifted by 0..8 r52 lanes (max 63+8=71 <= 72) */
  int np52;
} ifma_p_t;

static inline void ifma_p_init(ifma_p_t *ip, const mp_limb_t *P, int pn) {
  memset(ip, 0, sizeof(*ip));
  ip->np52 = (64 * pn + 51) / 52;
  uint64_t p52[72] = {0};
  ifma_to_r52_gen(p52, ip->np52, P, pn);
  for (int s = 0; s < 9; s++) memcpy(ip->P_sh[s] + s, p52, (size_t)ip->np52 * sizeof(uint64_t));
}

/* Generic ZMM-register full multiply a[0..an) * P[0..pn) -> r[0..an+pn), templated on NACC ZMMs */
#define DEFINE_IFMA_PMUL(NAME, NACC) \
static void NAME(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int pn) { \
  int na52 = (64 * an + 51) / 52; \
  int np52 = ip->np52; \
  uint64_t ar[48] __attribute__((aligned(64))); \
  ifma_to_r52_gen(ar, na52, a, an); \
  __m512i alo[NACC], ahi[NACC]; \
  for (int k = 0; k < (NACC); k++) { alo[k] = _mm512_setzero_si512(); ahi[k] = _mm512_setzero_si512(); } \
  int nt = (na52 + 7) / 8; \
  for (int t = 0; t < nt; t++) { \
    int rmax = (t == nt - 1) ? (na52 - 8 * t) : 8; \
    for (int s = 0; s < rmax; s++) { \
      __m512i va = _mm512_set1_epi64((long long)ar[8 * t + s]); \
      int nvec = (np52 + s + 7) / 8; \
      if (t + nvec > (NACC)) nvec = (NACC) - t; \
      for (int j = 0; j < nvec; j++) { \
        __m512i vp = _mm512_load_si512(ip->P_sh[s] + 8 * j); \
        alo[t + j] = _mm512_madd52lo_epu64(alo[t + j], va, vp); \
        ahi[t + j] = _mm512_madd52hi_epu64(ahi[t + j], va, vp); \
      } \
    } \
  } \
  const __m512i vZ = _mm512_setzero_si512(); \
  const __m512i vM52 = _mm512_set1_epi64((long long)((1ULL << 52) - 1)); \
  const __m512i vH12 = _mm512_set1_epi64((long long)~((1ULL << 52) - 1)); \
  __m512i s[NACC], c1[NACC], r1[NACC]; \
  s[0] = _mm512_add_epi64(alo[0], IFMA_SHL1(ahi[0], vZ)); \
  for (int k = 1; k < (NACC); k++) s[k] = _mm512_add_epi64(alo[k], IFMA_SHL1(ahi[k], ahi[k - 1])); \
  for (int k = 0; k < (NACC); k++) { c1[k] = _mm512_srli_epi64(s[k], 52); r1[k] = _mm512_and_si512(s[k], vM52); } \
  s[0] = _mm512_add_epi64(r1[0], IFMA_SHL1(c1[0], vZ)); \
  __m512i or_ = s[0]; \
  for (int k = 1; k < (NACC); k++) { s[k] = _mm512_add_epi64(r1[k], IFMA_SHL1(c1[k], c1[k - 1])); or_ = _mm512_or_si512(or_, s[k]); } \
  uint64_t out52[8 * (NACC)] __attribute__((aligned(64))); \
  for (int k = 0; k < (NACC); k++) _mm512_store_si512(out52 + 8 * k, s[k]); \
  if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12) != 0, 0)) ifma_fix_r52(out52, (NACC)); \
  ifma_from_r52_gen(r, an + pn, out52, 8 * (NACC)); \
}

DEFINE_IFMA_PMUL(ifma_pmul_7,  7)  /* c=16: 17x26 (54 r52 <= 56) & 11x26 (46 r52 <= 56) */
DEFINE_IFMA_PMUL(ifma_pmul_9,  9)  /* c=20: 21x32 (66 r52 <= 72) & 13x32 */
DEFINE_IFMA_PMUL(ifma_pmul_11, 11) /* c=24: 25x39 (80 r52 <= 88) & 16x39 */
DEFINE_IFMA_PMUL(ifma_pmul_14, 14) /* c=32: 33x51 (105 r52 <= 112) & 20x51 */

/* Fast fully-unrolled low-product (a[0..an) * P) mod 2^(64c) -> r[0..c) */
#define DEFINE_IFMA_PMULLO(NAME, NLO) \
static void NAME(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int c) { \
  if (an > c) an = c; \
  int na52 = (64 * an + 51) / 52; \
  if (na52 > 8 * (NLO)) na52 = 8 * (NLO); \
  uint64_t ar[8 * (NLO)] __attribute__((aligned(64))); \
  ifma_to_r52_gen(ar, na52, a, an); \
  for (int i = na52; i < 8 * (NLO); i++) ar[i] = 0; \
  __m512i alo[NLO], ahi[NLO]; \
  for (int k = 0; k < (NLO); k++) { alo[k] = _mm512_setzero_si512(); ahi[k] = _mm512_setzero_si512(); } \
  _Pragma("GCC unroll 8") \
  for (int t = 0; t < (NLO); t++) { \
    if (8 * t >= na52) break; \
    _Pragma("GCC unroll 8") \
    for (int s = 0; s < 8; s++) { \
      __m512i va = _mm512_set1_epi64((long long)ar[8 * t + s]); \
      _Pragma("GCC unroll 8") \
      for (int j = 0; j < (NLO) - t; j++) { \
        __m512i vp = _mm512_load_si512(ip->P_sh[s] + 8 * j); \
        alo[t + j] = _mm512_madd52lo_epu64(alo[t + j], va, vp); \
        ahi[t + j] = _mm512_madd52hi_epu64(ahi[t + j], va, vp); \
      } \
    } \
  } \
  const __m512i vZ = _mm512_setzero_si512(); \
  const __m512i vM52 = _mm512_set1_epi64((long long)((1ULL << 52) - 1)); \
  const __m512i vH12 = _mm512_set1_epi64((long long)~((1ULL << 52) - 1)); \
  __m512i s[NLO], c1[NLO], r1[NLO]; \
  s[0] = _mm512_add_epi64(alo[0], IFMA_SHL1(ahi[0], vZ)); \
  for (int k = 1; k < (NLO); k++) s[k] = _mm512_add_epi64(alo[k], IFMA_SHL1(ahi[k], ahi[k - 1])); \
  for (int k = 0; k < (NLO); k++) { c1[k] = _mm512_srli_epi64(s[k], 52); r1[k] = _mm512_and_si512(s[k], vM52); } \
  s[0] = _mm512_add_epi64(r1[0], IFMA_SHL1(c1[0], vZ)); \
  __m512i or_ = s[0]; \
  for (int k = 1; k < (NLO); k++) { s[k] = _mm512_add_epi64(r1[k], IFMA_SHL1(c1[k], c1[k - 1])); or_ = _mm512_or_si512(or_, s[k]); } \
  uint64_t out52[8 * (NLO)] __attribute__((aligned(64))); \
  for (int k = 0; k < (NLO); k++) _mm512_store_si512(out52 + 8 * k, s[k]); \
  if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12) != 0, 0)) ifma_fix_r52(out52, (NLO)); \
  ifma_from_r52_gen(r, c, out52, 8 * (NLO)); \
}

/* FUSED zero-spill split-send full multiply:
 * Phase 1 uses ONLY 2*NLO ZMMs, emits r[0..c) immediately, and passes ONLY one scalar carry_to_hi across emit_lo (ZERO ZMM spills!).
 * Phase 2 uses ONLY 2*(NACC-NLO) ZMMs (<= 18 ZMMs even for c=32!) and resolves only upper digits [8*NLO..8*NACC). */
#define DEFINE_IFMA_PMUL_SPLIT(NAME, NLO, NACC) \
static void NAME(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int pn, int c, \
                 void (*emit_lo)(void *, const mp_limb_t *, int), void *ctx) { \
  enum { NHI_ = (NACC) - (NLO) }; \
  int na52 = (64 * an + 51) / 52; \
  int np52 = ip->np52; \
  uint64_t ar[48] __attribute__((aligned(64))); \
  ifma_to_r52_gen(ar, na52, a, an); \
  for (int i = na52; i < 48; i++) ar[i] = 0; \
  int nt = (na52 + 7) / 8; \
  uint64_t out52[8 * (NACC)] __attribute__((aligned(64))); \
  uint64_t carry_to_hi; \
  /* Phase 1: ONLY terms with t + j < NLO (2*NLO ZMMs, zero spills!) */ \
  { \
    __m512i alo[NLO], ahi[NLO]; \
    for (int k = 0; k < (NLO); k++) { alo[k] = _mm512_setzero_si512(); ahi[k] = _mm512_setzero_si512(); } \
    for (int t = 0; t < nt && t < (NLO); t++) { \
      int rmax = (t == nt - 1) ? (na52 - 8 * t) : 8; \
      for (int s = 0; s < rmax; s++) { \
        __m512i va = _mm512_set1_epi64((long long)ar[8 * t + s]); \
        int nvec = (NLO) - t; \
        for (int j = 0; j < nvec; j++) { \
          __m512i vp = _mm512_load_si512(ip->P_sh[s] + 8 * j); \
          alo[t + j] = _mm512_madd52lo_epu64(alo[t + j], va, vp); \
          ahi[t + j] = _mm512_madd52hi_epu64(ahi[t + j], va, vp); \
        } \
      } \
    } \
    const __m512i vZ = _mm512_setzero_si512(); \
    const __m512i vM52 = _mm512_set1_epi64((long long)((1ULL << 52) - 1)); \
    const __m512i vH12 = _mm512_set1_epi64((long long)~((1ULL << 52) - 1)); \
    uint64_t hi_c = (uint64_t)_mm_extract_epi64(_mm512_extracti64x2_epi64(ahi[(NLO) - 1], 3), 1); \
    __m512i s[NLO], c1[NLO], r1[NLO]; \
    s[0] = _mm512_add_epi64(alo[0], IFMA_SHL1(ahi[0], vZ)); \
    for (int k = 1; k < (NLO); k++) s[k] = _mm512_add_epi64(alo[k], IFMA_SHL1(ahi[k], ahi[k - 1])); \
    for (int k = 0; k < (NLO); k++) { c1[k] = _mm512_srli_epi64(s[k], 52); r1[k] = _mm512_and_si512(s[k], vM52); } \
    uint64_t c1_c = (uint64_t)_mm_extract_epi64(_mm512_extracti64x2_epi64(c1[(NLO) - 1], 3), 1); \
    s[0] = _mm512_add_epi64(r1[0], IFMA_SHL1(c1[0], vZ)); \
    __m512i or_ = s[0]; \
    for (int k = 1; k < (NLO); k++) { s[k] = _mm512_add_epi64(r1[k], IFMA_SHL1(c1[k], c1[k - 1])); or_ = _mm512_or_si512(or_, s[k]); } \
    for (int k = 0; k < (NLO); k++) _mm512_store_si512(out52 + 8 * k, s[k]); \
    uint64_t fix_c = 0; \
    if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12) != 0, 0)) fix_c = ifma_fix_r52(out52, (NLO)); \
    carry_to_hi = hi_c + c1_c + fix_c; \
  } \
  ifma_from_r52_gen(r, c, out52, 8 * (NLO)); \
  emit_lo(ctx, r, c); \
  /* Phase 2: ONLY terms with t + j >= NLO (2*NHI_ ZMMs, zero overlap with Phase 1!) */ \
  { \
    __m512i alo[NHI_], ahi[NHI_]; \
    alo[0] = _mm512_set_epi64(0, 0, 0, 0, 0, 0, 0, (long long)carry_to_hi); \
    ahi[0] = _mm512_setzero_si512(); \
    for (int k = 1; k < NHI_; k++) { alo[k] = _mm512_setzero_si512(); ahi[k] = _mm512_setzero_si512(); } \
    for (int t = 0; t < nt; t++) { \
      int rmax = (t == nt - 1) ? (na52 - 8 * t) : 8; \
      for (int s = 0; s < rmax; s++) { \
        __m512i va = _mm512_set1_epi64((long long)ar[8 * t + s]); \
        int j0 = (t < (NLO)) ? ((NLO) - t) : 0; \
        int nvec = (np52 + s + 7) / 8; \
        if (t + nvec > (NACC)) nvec = (NACC) - t; \
        for (int j = j0; j < nvec; j++) { \
          __m512i vp = _mm512_load_si512(ip->P_sh[s] + 8 * j); \
          int idx = t + j - (NLO); \
          alo[idx] = _mm512_madd52lo_epu64(alo[idx], va, vp); \
          ahi[idx] = _mm512_madd52hi_epu64(ahi[idx], va, vp); \
        } \
      } \
    } \
    const __m512i vZ = _mm512_setzero_si512(); \
    const __m512i vM52 = _mm512_set1_epi64((long long)((1ULL << 52) - 1)); \
    const __m512i vH12 = _mm512_set1_epi64((long long)~((1ULL << 52) - 1)); \
    __m512i s[NHI_], c1[NHI_], r1[NHI_]; \
    s[0] = _mm512_add_epi64(alo[0], IFMA_SHL1(ahi[0], vZ)); \
    for (int k = 1; k < NHI_; k++) s[k] = _mm512_add_epi64(alo[k], IFMA_SHL1(ahi[k], ahi[k - 1])); \
    for (int k = 0; k < NHI_; k++) { c1[k] = _mm512_srli_epi64(s[k], 52); r1[k] = _mm512_and_si512(s[k], vM52); } \
    s[0] = _mm512_add_epi64(r1[0], IFMA_SHL1(c1[0], vZ)); \
    __m512i or_ = s[0]; \
    for (int k = 1; k < NHI_; k++) { s[k] = _mm512_add_epi64(r1[k], IFMA_SHL1(c1[k], c1[k - 1])); or_ = _mm512_or_si512(or_, s[k]); } \
    for (int k = 0; k < NHI_; k++) _mm512_store_si512(out52 + 8 * ((NLO) + k), s[k]); \
    if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12) != 0, 0)) ifma_fix_r52(out52 + 8 * (NLO), NHI_); \
  } \
  ifma_from_r52_gen(r, an + pn, out52, 8 * (NACC)); \
}

DEFINE_IFMA_PMUL_SPLIT(ifma_pmul_split_3_7,  3, 7)
DEFINE_IFMA_PMUL_SPLIT(ifma_pmul_split_4_9,  4, 9)
DEFINE_IFMA_PMUL_SPLIT(ifma_pmul_split_4_11, 4, 11)
DEFINE_IFMA_PMUL_SPLIT(ifma_pmul_split_5_14, 5, 14)

/* ---- Zen 5: fully unrolled split product for the stage shapes (an = c + 1), every loop bound a constant ----
 * The hi half of a_i * p_m belongs to digit i + m + 1: multiplying by P_sh[s + 1] instead of P_sh[s] lands it in the
 * same output vector as the lo half, so one accumulator per output vector takes both (no lane shift of hi parts).
 * Each output vector has NSET accumulators (by a-digit index mod NSET) to cut the IFMA dependency chains. Lanes
 * stay < 2^60 (at most 2 * 41 terms below 2^52 each), one carry step + the rare ripple fix normalizes. */
#define IFMA_AI static inline __attribute__((always_inline))
IFMA_AI uint64_t ifma_phase_u(const ifma_p_t *ip, const uint64_t *ar, const int NA52, const int NP52,
                              const int K0, const int NV, const int NSET, uint64_t cin, uint64_t *out52) {
  __m512i acc[4][10];
#pragma GCC unroll 4
  for (int q = 0; q < 4; q++)
#pragma GCC unroll 10
    for (int k = 0; k < 10; k++) acc[q][k] = _mm512_setzero_si512();
  acc[0][0] = _mm512_set_epi64(0, 0, 0, 0, 0, 0, 0, (long long)cin);
#pragma GCC unroll 64
  for (int i = 0; i < NA52; i++) {
    const int t = i >> 3, s = i & 7, q = i % NSET;
    int any = 0;
#pragma GCC unroll 10
    for (int k = 0; k < NV; k++) { const int j = K0 + k - t; if (j >= 0 && 8 * j < NP52 + s + 1) any = 1; }
    if (!any) continue;
    const __m512i va = _mm512_set1_epi64((long long)ar[i]);
#pragma GCC unroll 10
    for (int k = 0; k < NV; k++) {
      const int j = K0 + k - t;
      if (j < 0) continue;
      if (8 * j < NP52 + s) acc[q][k] = _mm512_madd52lo_epu64(acc[q][k], va, _mm512_load_si512(ip->P_sh[s] + 8 * j));
      if (8 * j < NP52 + s + 1) acc[q][k] = _mm512_madd52hi_epu64(acc[q][k], va, _mm512_load_si512(ip->P_sh[s + 1] + 8 * j));
    }
  }
  const __m512i vZ = _mm512_setzero_si512();
  const __m512i vM52 = _mm512_set1_epi64((long long)((1ULL << 52) - 1));
  const __m512i vH12 = _mm512_set1_epi64((long long)~((1ULL << 52) - 1));
  __m512i v[10], cy[10];
#pragma GCC unroll 10
  for (int k = 0; k < NV; k++) {
    v[k] = acc[0][k];
    if (NSET > 1) v[k] = _mm512_add_epi64(v[k], acc[1][k]);
    if (NSET > 2) v[k] = _mm512_add_epi64(v[k], acc[2][k]);
    if (NSET > 3) v[k] = _mm512_add_epi64(v[k], acc[3][k]);
    cy[k] = _mm512_srli_epi64(v[k], 52);
    v[k] = _mm512_and_si512(v[k], vM52);
  }
  uint64_t ctop = (uint64_t)_mm_extract_epi64(_mm512_extracti64x2_epi64(cy[NV - 1], 3), 1);
  __m512i or_ = vZ;
#pragma GCC unroll 10
  for (int k = 0; k < NV; k++) {
    v[k] = _mm512_add_epi64(v[k], IFMA_SHL1(cy[k], k ? cy[k - 1] : vZ));
    or_ = _mm512_or_si512(or_, v[k]);
    _mm512_store_si512(out52 + 8 * (K0 + k), v[k]);
  }
  if (__builtin_expect(_mm512_test_epi64_mask(or_, vH12) != 0, 0)) ctop += ifma_fix_r52(out52 + 8 * K0, NV);
  return ctop;
}
IFMA_AI void ifma_split_u(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, const int an, const int pn, const int c,
                          const int NA52, const int NP52, const int NLO, const int NACC, const int NS1, const int NS2,
                          void (*emit_lo)(void *, const mp_limb_t *, int), void *ctx) {
  uint64_t ar[8 * ((NA52 + 7) / 8)] __attribute__((aligned(64)));
  uint64_t out52[8 * NACC] __attribute__((aligned(64)));
  ifma_to_r52_gen(ar, NA52, a, an);
  uint64_t cin = ifma_phase_u(ip, ar, NA52, NP52, 0, NLO, NS1, 0, out52);
  if (emit_lo) { ifma_from_r52_gen(r, c, out52, 8 * NLO); emit_lo(ctx, r, c); }
  ifma_phase_u(ip, ar, NA52, NP52, NLO, NACC - NLO, NS2, cin, out52);
  ifma_from_r52_gen(r, an + pn, out52, 8 * NACC);
}
static void ifma_split_u16(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, void (*e)(void *, const mp_limb_t *, int), void *x) { ifma_split_u(ip, r, a, 17, 26, 16, 21, 32, 3, 7, 4, 4, e, x); }
static void ifma_split_u20(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, void (*e)(void *, const mp_limb_t *, int), void *x) { ifma_split_u(ip, r, a, 21, 32, 20, 26, 40, 4, 9, 4, 4, e, x); }
static void ifma_split_u24(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, void (*e)(void *, const mp_limb_t *, int), void *x) { ifma_split_u(ip, r, a, 25, 39, 24, 31, 48, 4, 11, 4, 3, e, x); }
static void ifma_split_u32(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, void (*e)(void *, const mp_limb_t *, int), void *x) { ifma_split_u(ip, r, a, 33, 51, 32, 41, 63, 5, 14, 4, 2, e, x); }
static int IFMA_OLDSPLIT = -1;   /* env PIPE_IFMA_OLDSPLIT=1: the earlier runtime-loop split product (A/B timing) */
static inline int ifma_fast_split(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int pn, int c,
                                  void (*emit_lo)(void *, const mp_limb_t *, int), void *ctx) {
  if (__builtin_expect(IFMA_OLDSPLIT < 0, 0)) IFMA_OLDSPLIT = getenv("PIPE_IFMA_OLDSPLIT") && atoi(getenv("PIPE_IFMA_OLDSPLIT")) > 0;
  if (IFMA_OLDSPLIT || an != c + 1) return 0;
  if (c == 32 && pn == 51 && ip->np52 == 63) { ifma_split_u32(ip, r, a, emit_lo, ctx); return 1; }
  if (c == 16 && pn == 26 && ip->np52 == 32) { ifma_split_u16(ip, r, a, emit_lo, ctx); return 1; }
  if (c == 24 && pn == 39 && ip->np52 == 48) { ifma_split_u24(ip, r, a, emit_lo, ctx); return 1; }
  if (c == 20 && pn == 32 && ip->np52 == 40) { ifma_split_u20(ip, r, a, emit_lo, ctx); return 1; }
  return 0;
}

static inline int ifma_pmul_split(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int pn, int c,
                                  void (*emit_lo)(void *, const mp_limb_t *, int), void *ctx) {
  if (ifma_fast_split(ip, r, a, an, pn, c, emit_lo, ctx)) return 1;
  int nout52 = (64 * (an + pn) + 51) / 52;
  if (c <= 19 && nout52 <= 56)      { ifma_pmul_split_3_7(ip, r, a, an, pn, c, emit_lo, ctx); return 1; }
  else if (c <= 26 && nout52 <= 72) { ifma_pmul_split_4_9(ip, r, a, an, pn, c, emit_lo, ctx); return 1; }
  else if (c <= 26 && nout52 <= 88) { ifma_pmul_split_4_11(ip, r, a, an, pn, c, emit_lo, ctx); return 1; }
  else if (c <= 32 && nout52 <= 112){ ifma_pmul_split_5_14(ip, r, a, an, pn, c, emit_lo, ctx); return 1; }
  return 0;
}

static inline int ifma_pmul(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int pn) {
  { int c_ = an - 1; if (ifma_fast_split(ip, r, a, an, pn, c_, 0, 0)) return 1; }
  int nout52 = (64 * (an + pn) + 51) / 52;
  if (nout52 <= 56)      { ifma_pmul_7(ip, r, a, an, pn); return 1; }
  else if (nout52 <= 72) { ifma_pmul_9(ip, r, a, an, pn); return 1; }
  else if (nout52 <= 88) { ifma_pmul_11(ip, r, a, an, pn); return 1; }
  else if (nout52 <= 112){ ifma_pmul_14(ip, r, a, an, pn); return 1; }
  return 0;
}

DEFINE_IFMA_PMULLO(ifma_pmullo_3, 3) /* c <= 19 (24 r52 = 1248 bits) */
DEFINE_IFMA_PMULLO(ifma_pmullo_4, 4) /* c <= 26 (32 r52 = 1664 bits) */
DEFINE_IFMA_PMULLO(ifma_pmullo_5, 5) /* c <= 32 (40 r52 = 2080 bits) */

static inline int ifma_pmullo(const ifma_p_t *ip, mp_limb_t *r, const mp_limb_t *a, int an, int c) {
  if (c <= 19)      { ifma_pmullo_3(ip, r, a, an, c); return 1; }
  else if (c <= 26) { ifma_pmullo_4(ip, r, a, an, c); return 1; }
  else if (c <= 32) { ifma_pmullo_5(ip, r, a, an, c); return 1; }
  return 0;
}

#endif /* __AVX512IFMA__ */
#endif /* PIPE_IFMA_H */
