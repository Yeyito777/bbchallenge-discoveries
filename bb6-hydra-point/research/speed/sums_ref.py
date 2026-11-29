#!/usr/bin/env python3
"""Reference model for the lazy-sum recursion (speed/DESIGN.md, "Sums instead of adds").

The engine's recursion with no additions on the main thread above the pipeline and no carries anywhere:

  A(x, K) = q * P_K + B(r, K)   for ANY split x = q * L^K + r with q, r >= 0  (r need not be below L^K)
  B(r, K) = A(A(r, K/2), K - K/2)                    P_K = 3^(w K), w steps per limb, L = 2^w

(H(2q + r) = 3q + H(r) for every r >= 0, then induction on the number of steps; found by lane DISK, 2026-11-12,
after the first version of this model carried between ranges.)

A value is never added up. It is kept as a list of addends, all aligned at limb 0 (a product and the B part it
belongs to). Whoever needs limbs [lo, hi) of the value sums that range of every addend, as plain integers:
  - a node's worker sums the [K, top) range of every addend and multiplies the sum by P_K;
  - the recursion goes on with every addend cut to its limbs [0, K);
  - the main thread sums the [0, PIPEK) ranges and feeds the pipeline. Its sum r may exceed L^PIPEK by a few bits:
    the pipeline takes r mod L^PIPEK and the excess c = r >> PIPEK limbs adds the addend c * P_PIPEK (a table).
No carry passes between ranges: a range's overflow simply stays in the top bits of that consumer's sum.

Checks: every result against plain iteration, random inputs, limbs of 2..8 bits. Prints how many limbs the main
thread sums per pipeline node, how many addends a product reads, and the largest excess seen.
"""
import random, sys

def H(n): return 3 * n // 2
def Hn(x, k):
    for _ in range(k): x = H(x)
    return x

class Model:
    def __init__(self, w, pipek):
        self.w, self.pipek = w, pipek
        self.main_limbs = self.pipe_nodes = 0     # limbs of addends the main thread reads; pipeline nodes
        self.prod = self.prod_addends = 0         # products; addends their range sums read
        self.max_addends = self.max_excess = 0    # longest list; largest c at the pipeline

    def limbs(self, a): return (a.bit_length() + self.w - 1) // self.w
    def cut(self, a, top): return a if top is None else a & ((1 << (self.w * top)) - 1)

    # value = sum of the addends, each cut to its limbs [0, top) (top None: whole). Returns the addends of H^(wK)(value).
    def A(self, addends, top, K):
        w = self.w
        parts = [self.cut(a, top) >> (w * K) for a in addends]
        q = sum(parts)                                   # the worker's range sum: plain integers, no carry in or out
        self.max_addends = max(self.max_addends, len(addends))
        out = self.B(addends, K)                         # the main thread goes on; the product runs beside it
        if q:
            self.prod += 1; self.prod_addends += sum(1 for p in parts if p)
            out = [q * 3 ** (w * K)] + out
        return out

    # B on the addends cut to limbs [0, K)
    def B(self, addends, K):
        w = self.w
        if K <= self.pipek:
            r = sum(self.cut(a, K) for a in addends)     # the main thread's sum
            self.main_limbs += sum(min(self.limbs(a), K) for a in addends); self.pipe_nodes += 1
            c = r >> (w * K); self.max_excess = max(self.max_excess, c)
            out = [Hn(r & ((1 << (w * K)) - 1), w * K)]  # the pipeline, on exactly K limbs
            if c: out.append(c * 3 ** (w * K))           # the excess: a small multiple of P_K
            return out
        k1 = K // 2
        mid = self.A(addends, K, k1)                     # first half: every addend cut to [0, K)
        return self.A(mid, None, K - k1)                 # second half: on all of the first half's addends

    def run(self, x, K): return sum(self.A([x], None, K))

def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 20261112
    rnd = random.Random(seed)
    cases = 0
    for w in (2, 3, 4, 8):
        for pipek in (1, 2, 4):
            for K in (pipek, 2 * pipek, 8 * pipek, 32 * pipek, 64 * pipek):
                for trial in range(12):
                    M = Model(w, pipek)
                    nbits = rnd.choice([1, w * K // 2 + 1, w * K, w * K + 5, 2 * w * K + 3])
                    x = rnd.getrandbits(nbits) | (1 << (nbits - 1))
                    if trial % 4 == 3: x = max(1, (1 << nbits) - 1 - rnd.getrandbits(3))   # long runs of ones
                    assert M.run(x, K) == Hn(x, w * K), (w, pipek, K, x)
                    cases += 1
    print(f"{cases} cases match plain iteration")
    M = Model(8, 16)                                     # an engine-like shape: 1,024 pipeline nodes
    K = 16 * 1024
    x = rnd.getrandbits(8 * K)
    assert M.run(x, K) == Hn(x, 8 * K)
    print(f"shape K = {K // 16} pipeline nodes: main reads {M.main_limbs / M.pipe_nodes / 16:.2f} node-lengths of "
          f"addends per pipeline node; products {M.prod}, addends per product {M.prod_addends / M.prod:.2f}, "
          f"longest list {M.max_addends}, largest excess at the pipeline {M.max_excess}")

if __name__ == "__main__":
    main()
