#!/usr/bin/env python3
"""Size simulator for hydra.c's recursion (ALPHA split, limb-aligned, optional truncation).
Walks the recursion with exact-enough sizes (x_j has ~ log2(x0) + j*log2(1.5) bits), memoized on
(depth, K, n, bl), and reports per depth: node count, product shapes (an x bn limbs) and totals."""
import sys, math
from functools import lru_cache
from collections import defaultdict
L3 = math.log2(3); L15 = math.log2(1.5)

def run(N, alpha=0.5, leafk=1, trunc_bits=0, x0=10, top=None):
    K0, rem = divmod(N, 64)
    bits0 = math.log2(x0) + rem * L15
    per = defaultdict(lambda: defaultdict(int))     # depth -> (an, bn) -> count
    nodes = defaultdict(int)
    def split(K, d=99):
        if top and d < len(top): a = int(K * top[d]); return 1 if a < 1 else (K - 1 if a >= K else a)
        a = int(K * alpha); return 1 if a < 1 else (K - 1 if a >= K else a)
    def plimbs(K): return math.ceil(64 * K * L3 / 64) + 0  # limbs of 3^(64K)
    @lru_cache(maxsize=None)
    def A(d, K, nbits, bl):
        # nbits: bits of input (float); bl: truncation limbs (0 = none). returns (out bits, {(d, an, bn): count}, {d: nodes})
        n = math.ceil(nbits / 64)
        if bl:
            n = min(n, K + bl); nbits = min(nbits, 64 * (K + bl))
            if bl >= n + K * 0.585 + 2: bl = 0
        prods = defaultdict(int); nd = defaultdict(int); nd[d] += 1
        qn = n - K if n > K else 0
        rbits = min(nbits, 64 * K)
        if qn:
            pn = plimbs(K)
            if bl: pn = min(pn, bl); qn = min(qn, bl)
            prods[(d, qn, pn)] += 1
        if K <= leafk:
            ob = rbits + 64 * K * L15
        else:
            k1 = split(K, d)
            m, p1, n1 = A(d + 1, k1, rbits, bl + (K - k1) if bl else 0)
            o, p2, n2 = A(d + 1, K - k1, m, bl)
            for t in (p1, p2):
                for k, v in t.items(): prods[k] += v
            for t in (n1, n2):
                for k, v in t.items(): nd[k] += v
            ob = o
        if qn: ob = max(ob, (nbits - 64 * K) + 64 * K * L3) + 1e-9
        if bl: ob = min(ob, 64 * bl)
        return ob, dict(prods), dict(nd)
    bl = math.ceil(trunc_bits / 64) if trunc_bits else 0
    ob, prods, nd = A(0, K0, bits0, bl)
    return ob, prods, nd

if __name__ == "__main__":
    N = int(sys.argv[1]); alpha = float(sys.argv[2]) if len(sys.argv) > 2 else 0.5
    tb = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    ob, prods, nd = run(N, alpha, trunc_bits=tb)
    print(f"N={N} out_bits~{ob:.4g}")
    byd = defaultdict(list)
    for (d, a, b), c in prods.items(): byd[d].append((a, b, c))
    tot = 0
    for d in sorted(byd):
        outl = sum((a + b) * c for a, b, c in byd[d]); tot += outl
        big = max(byd[d], key=lambda t: t[0] + t[1])
        print(f"d={d:2d} nodes={nd.get(d,0):>14} prods={sum(c for *_, c in byd[d]):>14} out_limbs={outl:.3e} ({outl*8/1e12:8.3f} TB) biggest {big[0]:.3e}x{big[1]:.3e}")
    print(f"total product output {tot:.3e} limbs = {tot*8/1e12:.2f} TB; per step-limb {tot/(N/64):.2f}")

def disk(prods, thr):
    tot = big = 0
    for (d, a, b), c in prods.items():
        tot += (a + b) * c
        if a + b > thr: big += (a + b) * c
    return tot, big
