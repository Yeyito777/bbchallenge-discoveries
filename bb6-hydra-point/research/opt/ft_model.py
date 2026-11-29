# Cost model: FFT trading (k-ary node, transforms reused, MACs in the frequency domain) vs the D&C (binary,
# ternary) with cached transforms of the powers of 3. Exact pair counts by enumeration.
# Units per node, then per step per binary level (divide by K * log2(arity)).
#   flops: transform of L points = L*log2(L)/2 butterflies; MAC or pointwise product = L butterfly-equivalents.
#   streams (memory- or disk-bound): transform = 2 passes (read+write) = 4L point transfers;
#            MAC = 2L (two input arrays; accumulator tiled in cache); pointwise in D&C fused into a pass = 1L.
# c = bits per transform point (cancels except through log2). Everything at bit level; L, K in bits.
import math, sys
LG3 = math.log2(3)
def nb(bits, L): return math.ceil(bits / L - 1e-9)
def tf(pts): return pts * math.log2(pts) / 2
def dnc(K, fr, c):
    """D&C node of K steps (input K bits), children fractions fr; each child's product q*3^(f K), output K(1+.585 F_i)."""
    fl = st = 0; F = 0
    for f in fr:
        F += f; pts = K * (1 + (LG3 - 1) * F) / c
        fl += 2 * tf(pts) + pts; st += 2 * 4 * pts + pts
    lev = -sum(f * math.log2(f) for f in fr)
    return fl / (K * lev), st / (K * lev)
def ftrade(K, k, c):
    L = K / k; pts = 2 * L / c
    nP = nb(LG3 * L, L)                  # blocks of a child block sum P_i (2)
    macs = 0
    for j in range(1, k):                # window of child j: coefficient blocks j-1, j of Z_j(X)
        for s in (j - 1, j):
            nyp = nb(LG3 * j * L, L)
            macs += sum(1 for m in range(k) if 0 <= s - m < nyp)
            for i in range(j - 1):       # i = j-1 enters with power 3^0: integer add, no MAC
                for t in range(nP):
                    n = s - i - t
                    if 0 <= n < nb(LG3 * (j - 1 - i) * L, L): macs += 1
    nS = nb(LG3 * K, L)                  # node output S_K = sum_i X^i 3^((k-1-i)L) P_i, all blocks
    for s in range(nS):
        for i in range(k - 1):
            for t in range(nP):
                n = s - i - t
                if 0 <= n < nb(LG3 * (k - 1 - i) * L, L): macs += 1
    nfwd = k + nP * k                    # y blocks + P blocks
    ninv = (k - 1) + nS                  # one inverse per child window (half-shift combine) + S_K blocks
    fl = (nfwd + ninv) * tf(pts) + macs * pts
    st = (nfwd + ninv) * 4 * pts + macs * 2 * pts
    lev = math.log2(k)
    return fl / (K * lev), st / (K * lev), macs, nfwd, ninv
c = 64
print("per step per binary level; ratio = scheme / binary D&C (lower is better)")
print("%-10s %-14s %8s %8s   %s" % ("K bits", "scheme", "flops", "streams", "detail"))
for lgK in (16, 24, 32, 40, 44):
    K = 2.0 ** lgK
    bf, bs = dnc(K, [.5, .5], c)
    tf3, ts3 = dnc(K, [.283, .331, .386], c)
    print("%-10s %-14s %8.3f %8.3f" % ("2^%d" % lgK, "binary D&C", 1, 1))
    print("%-10s %-14s %8.3f %8.3f" % ("", "ternary D&C", tf3 / bf, ts3 / bs))
    for k in (4, 8, 12, 16, 32):
        f, s, macs, nf, ni = ftrade(K, k, c)
        print("%-10s %-14s %8.3f %8.3f   MACs %d, fwd %d, inv %d per node" % ("", "FFTtrade k=%d" % k, f / bf, s / bs, macs, nf, ni))
