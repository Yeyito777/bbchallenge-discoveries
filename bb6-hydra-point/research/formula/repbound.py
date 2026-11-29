# Check the proven repetition bound: if e_r..e_{r+L-1} has period p (L >= p) then
#   L < log2(x_r) + p log2(3)   (<  0.585 r + 1.585 p + 3.25).
# Proof: the window says x_r = y_V (mod 2^L), y_V = A_V/(3^p - 2^p) the 2-adic periodic point with parities V^inf,
# so 2^L | x_r (3^p - 2^p) - A_V != 0, and |x_r (3^p-2^p) - A_V| < x_r 3^p.
import numpy as np, math
N = 1 << 22
b = np.fromfile('par_2e30.bits', dtype=np.uint8, count=N // 8 + 1024)
e = np.unpackbits(b, bitorder='little').astype(np.int8)
r = np.arange(N, dtype=np.float64)
log2x = math.log2(9.5083155098417066) + r * math.log2(1.5)
x = 10; lx = []
for t in range(40): lx.append(math.log2(x)); x = 3 * x // 2
log2x[:40] = lx
worst = -1e9; arg = None; init = []
for p in range(1, 513):
    agree = (e[:N + p] [:N] == e[p:N + p]).astype(np.int32)
    # run of agreements starting at each r (backward scan)
    run = np.zeros(N + 1, dtype=np.int64)
    a = agree[::-1]; z = np.zeros(N + 1, dtype=np.int64)
    # cumulative trick: run[r] = distance to next disagreement at or after r
    idx = np.where(agree == 0)[0]; nxt = np.full(N, N, dtype=np.int64)
    pos = np.searchsorted(idx, np.arange(N)); ok = pos < len(idx)
    nxt[ok] = idx[pos[ok]]
    L = p + (nxt - np.arange(N))
    slack = L - (log2x + p * math.log2(3))
    i = int(np.argmax(slack[:N - 4096]))
    if slack[i] > worst: worst, arg = float(slack[i]), (i, p, int(L[i]))
    init.append((L[0] / p, p, int(L[0])))
print('max over r < 2^22 - 4096, p <= 512 of  L - (log2 x_r + p log2 3) = %.3f  at (r, p, L) = %s   (theorem: < 0)' % (worst, arg))
init.sort(reverse=True)
print('largest initial repetition exponents L(0,p)/p:', [(round(a, 3), p, L) for a, p, L in init[:6]])
