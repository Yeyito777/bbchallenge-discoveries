#!/usr/bin/env python3
"""Peak-memory model for hydra.c's recursion at size N (optionally truncated to the last T bits).
Per depth d it takes the largest node: input n, product q x P (qn, pn limbs, after truncation), the first child's
output held in TMP while the second child runs. All depths on the current path hold their buffers at once
(products run concurrently with their subtrees), so the peak is about the sum over depths.
Scratch per in-flight product: FLINT fft_small ~7.5x the product bytes (hw/ measured); the four-step NTT keeps
two transforms of e x product bytes (e = 64 np / bits ~ 2.8) plus operands."""
import sys, math
from functools import lru_cache
L3 = math.log2(3); L15 = math.log2(1.5)

def per_depth(N, trunc_bits=0, x0=10, alpha=0.5):
    K0, rem = divmod(N, 64)
    bits0 = math.log2(x0) + rem * L15
    D = {}
    def split(K): return max(1, min(K - 1, int(K * alpha)))
    @lru_cache(maxsize=None)
    def A(d, K, nbits, bl):
        n = math.ceil(nbits / 64)
        if bl:
            n = min(n, K + bl); nbits = min(nbits, 64 * (K + bl))
            if bl >= n + K * 0.585 + 2: bl = 0
        qn = n - K if n > K else 0
        pn = math.ceil(K * L3)
        if bl: pn = min(pn, bl); qn = min(qn, bl)
        e = D.setdefault(d, dict(K=K, n=0, qn=0, pn=0, tmp=0, P=0))
        e['n'] = max(e['n'], n)
        if qn: e['qn'] = max(e['qn'], qn); e['pn'] = max(e['pn'], pn); e['P'] = max(e['P'], pn)
        rbits = min(nbits, 64 * K)
        if K <= 1: ob = rbits + 64 * K * L15
        else:
            k1 = split(K)
            m = A(d + 1, k1, rbits, bl + (K - k1) if bl else 0)
            e['tmp'] = max(e['tmp'], math.ceil(m / 64))
            ob = A(d + 1, K - k1, m, bl)
        if qn: ob = max(ob, (nbits - 64 * K) + 64 * K * L3)
        if bl: ob = min(ob, 64 * bl)
        return ob
    A(0, K0, bits0, math.ceil(trunc_bits / 64) if trunc_bits else 0)
    return D

if __name__ == "__main__":
    N = int(sys.argv[1]); tb = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    D = per_depth(N, tb)
    TB = 8 / 1e12
    tot = dict(T=0, tmp=0, P=0, fl=0, ntt=0)
    print(f"N={N} trunc_bits={tb}")
    print(" d        K limbs    max in(TB)  q(TB)   P(TB)  T=q*P(TB) TMP(TB)  flint scratch  4-step scratch")
    for d in sorted(D):
        e = D[d]; T = e['qn'] + e['pn'] if e['qn'] else 0
        fl = 7.5 * T; ntt = 2 * 2.8 * T + T
        tot['T'] += T; tot['tmp'] += e['tmp']; tot['P'] += e['P']; tot['fl'] += fl; tot['ntt'] += ntt
        if d <= 12: print(f"{d:2d} {e['K']:16.4g} {e['n']*TB:10.3f} {e['qn']*TB:7.3f} {e['P']*TB:7.3f} {T*TB:9.3f} {e['tmp']*TB:8.3f} {fl*TB:13.2f} {ntt*TB:14.2f}")
    out = D[0]['n']
    print(f"sums (TB): products T {tot['T']*TB:.2f}, TMP {tot['tmp']*TB:.2f}, powers {tot['P']*TB:.2f}, "
          f"flint scratch {tot['fl']*TB:.1f}, four-step scratch {tot['ntt']*TB:.1f}")
    live = (tot['T'] + tot['tmp'] + tot['P']) * TB
    print(f"live numbers (products + TMP + powers): {live:.1f} TB; + flint scratch: {live + tot['fl']*TB:.1f} TB; "
          f"+ four-step scratch: {live + tot['ntt']*TB:.1f} TB")
