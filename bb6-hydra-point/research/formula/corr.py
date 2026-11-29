# Correlation / bias tests of the parity sequence e_n against structured sequences.
import numpy as np, mpmath, sys, math
def load(path, n):
    b = np.fromfile(path, dtype=np.uint8, count=(n + 7) // 8)
    return np.unpackbits(b, bitorder='little')[:n].astype(np.int8)
N = 1 << 24
e = load('par_2e30.bits', N); se = 1 - 2 * e.astype(np.float64)
def z_of(x):  # x = +-1 sequence aligned with se
    m = min(len(x), len(se)); return float(np.dot(se[:m], x[:m]) / math.sqrt(m))
def report(name, x, lags=range(-8, 9)):
    zs = []
    for l in lags:
        if l >= 0: m = min(len(se) - l, len(x)); z = float(np.dot(se[l:l + m], x[:m]) / math.sqrt(m))
        else: m = min(len(se), len(x) + l); z = float(np.dot(se[:m], x[-l:-l + m]) / math.sqrt(m))
        zs.append((abs(z), l, z))
    zs.sort(reverse=True)
    print('%-44s max|z| over lags %d..%d = %5.2f (lag %d)   z at lag 0 = %5.2f' % (name, lags[0], lags[-1], zs[0][0], zs[0][1], [t[2] for t in zs if t[1] == 0][0]))
pm = lambda b: 1 - 2 * np.asarray(b, dtype=np.float64)
n = np.arange(N, dtype=np.float64)
mpmath.mp.prec = 200
for nm, a in (('log2 3', mpmath.log(3, 2)), ('log2 (3/2)', mpmath.log(1.5, 2)), ('log_{3/2} 2', 1 / mpmath.log(1.5, 2)), ('golden', (1 + mpmath.sqrt(5)) / 2)):
    # exact-enough Beatty: use integer arithmetic with a 128-bit fixed-point alpha
    A = np.uint64(int(mpmath.floor(a * 2**38))); fl = ((np.arange(N + 1, dtype=np.uint64) * A) >> np.uint64(38)).astype(np.int64)  # exact except ~2^-13 of n
    report('Beatty diff floor((n+1)a)-floor(na), a=%s' % nm, pm((fl[1:] - fl[:-1]) & 1))
    report('Beatty parity floor(na) mod 2, a=%s' % nm, pm(fl[:-1] & 1))
# binary digits of constants
mpmath.mp.prec = N + 64
for nm, val in (('log2 3', mpmath.log(3, 2)), ('pi', mpmath.pi), ('K3', None)):
    if val is None: continue
    f = val - mpmath.floor(val); bits = bin(int(mpmath.floor(f * mpmath.mpf(2) ** N)))[2:].zfill(N)
    report('binary digits of %s' % nm, pm(np.frombuffer(bits.encode(), dtype=np.uint8) - 48), range(-64, 65))
mpmath.mp.prec = 53
# bit n of 3^n  (= floor((3/2)^n) mod 2), bit 1 of 3^n, i.e. digits of (3/2)^n
M = 1 << 16; t = 1; b0 = []; 
for k in range(M): b0.append((t >> k) & 1); t *= 3
report('floor((3/2)^n) mod 2  (n<2^16)', pm(b0), range(-16, 17))
# fixed automatic / morphic sequences
tm = np.array([bin(k).count('1') & 1 for k in range(N)]); report('Thue-Morse', pm(tm), range(-16, 17))
rs = np.array([bin(k & (k >> 1)).count('1') & 1 for k in range(N)]); report('Rudin-Shapiro', pm(rs), range(-16, 17))
pdbl = np.array([((k + 1) & -(k + 1)).bit_length() & 1 for k in range(N)]); report('period-doubling', pm(pdbl), range(-16, 17))
pf = np.array([(((k + 1) // ((k + 1) & -(k + 1))) >> 1) & 1 for k in range(N)]); report('regular paperfolding', pm(pf), range(-16, 17))
kk = np.arange(1, N + 1); v = np.zeros(N, dtype=np.int64); x = kk.copy()
while True:
    msk = (x % 3 == 0)
    if not msk.any(): break
    v[msk] += 1; x[msk] //= 3
report('v_3(n+1) mod 2', pm(v & 1), range(-16, 17))
# parities of other orbits
for r in (2, 8, 11, 20):
    report('parity of H-orbit of %d' % r, pm(load('orb_%d.bits' % r, N)), range(-64, 65))
