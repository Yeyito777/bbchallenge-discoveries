#!/usr/bin/env python3
"""Numeric checks of the identities quoted in REPORT.md section 2.  python3 identities_check.py"""
import random
from fractions import Fraction
H = lambda x: x + (x >> 1)
rng = random.Random(1)

def parities(R, K):
    e, y = [], R
    for _ in range(K): e.append(y & 1); y = H(y)
    return e, y

# 1. H^K(R) = floor(3^K R / 2^K) - floor(P_K(R) / 2^K),  0 <= s_K < (3/2)^K,  P_K = 3^K R mod 2^K in its low K bits
bad = 0
for _ in range(20000):
    K = rng.randrange(0, 200); R = rng.getrandbits(rng.randrange(1, 400))
    e, y = parities(R, K)
    P = sum(e[i] * 2**i * 3**(K - 1 - i) for i in range(K))
    s = P >> K
    bad += not (y == (3**K * R >> K) - s and 0 <= s and s * 2**K < 3**K and (P - 3**K * R) % 2**K == 0 and 3**K * R == 2**K * y + P)
print("identity 1 (linear part minus late part):", "ok" if bad == 0 else f"{bad} FAILURES")

# 2. e_n = x_(n+1) mod 3, and the backward map ceil(2y/3) inverts H
x, bad = 10, 0
for n in range(5000):
    nx = H(x); bad += not (nx % 3 == x & 1 and -((-2 * nx) // 3) == x); x = nx
print("identity 2 (parity = next term mod 3; ceil(2y/3) undoes H):", "ok" if bad == 0 else f"{bad} FAILURES")

# 3. H^m(N) = what is left of N after m rounds of deleting every third element; H^m(10) is the element of index 10
L = list(range(4000)); ok = True
for m in range(1, 9):
    L = [v for i, v in enumerate(L) if i % 3 != 2]
    y = 10
    for _ in range(m): y = H(y)
    ok &= L[10] == y and all(L[i] == (lambda z: [z := H(z) for _ in range(m)][-1])(i) for i in range(40))
print("identity 3 (delete-every-third sieve):", "ok" if ok else "FAIL")

# 4. x_n - c (3/2)^n = phi(x_n) in [0,1), phi(z) = sum e_i(z) 2^i / 3^(i+1); phi(2u) = (2/3) phi(3u), phi(2u+1) = 1/3 + (2/3) phi(3u+1)
def phi(z, T=400):
    e, _ = parities(z, T); return sum(Fraction(e[i] * 2**i, 3**(i + 1)) for i in range(T))
c = 10 - phi(10, 900)
x, bad = 10, 0
for n in range(60):
    d = x - c * Fraction(3, 2)**n
    bad += not (0 <= d < 1 and abs(d - phi(x)) < Fraction(1, 10**40)); x = H(x)
for _ in range(200):
    u = rng.randrange(0, 10**6)
    bad += abs(phi(2 * u) - Fraction(2, 3) * phi(3 * u)) > Fraction(1, 10**40)
    bad += abs(phi(2 * u + 1) - Fraction(1, 3) - Fraction(2, 3) * phi(3 * u + 1)) > Fraction(1, 10**40)
print("identity 4 (phi and its two functional equations):", "ok" if bad == 0 else f"{bad} FAILURES", " c =", float(c))

# 5. the next block's input is (a value known before the block runs) minus s_K, and s_K takes about 1.5^K values
K = 12
vals = {(sum(parities(R, K)[0][i] * 2**i * 3**(K - 1 - i) for i in range(K))) >> K for R in range(2**K)}
print(f"identity 5: K={K}: s_K takes {len(vals)} distinct values over all 2^K inputs; (3/2)^K = {1.5**K:.0f}")
