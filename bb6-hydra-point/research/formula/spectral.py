import numpy as np, math
def load(path, n, off=0):
    b = np.fromfile(path, dtype=np.uint8, count=(n + off + 7) // 8)
    return np.unpackbits(b, bitorder='little')[off:off + n]
N = 1 << 26
e = 1 - 2 * load('par_2e30.bits', N).astype(np.float64)
f = 1 - 2 * load('orb8_26.bits', N).astype(np.float64)
lo, hi = 1 << 24, N
for l in (-40, -10, 0, 40):
    if l < 0: z = np.dot(e[lo:hi + l], f[lo - l:hi]) / math.sqrt(hi - lo + l)
    else: z = np.dot(e[lo + l:hi], f[lo:hi - l]) / math.sqrt(hi - lo - l)
    print('orbit 8 cross-corr on bits [2^24,2^26), lag %d: z = %.2f' % (l, z))
# arithmetic-progression bias: mean of e_n over n = a mod q
M = 1 << 28
E = load('par_2e30.bits', M).astype(np.float64)
worst = (0, 0, 0); tot = 0; cnt = 0
for q in list(range(2, 513)) + [2**k for k in range(10, 17)] + [3**k for k in range(6, 11)]:
    m = (M // q) * q; s = E[:m].reshape(-1, q).sum(axis=0); n = m // q
    z = (s - n / 2) / math.sqrt(n / 4)
    chi = float((z**2).sum()); dof = q
    zz = (chi - dof) / math.sqrt(2 * dof)
    if abs(zz) > abs(worst[0]): worst = (zz, q, float(np.abs(z).max()))
print('AP bias (n mod q, q=2..512, 2^10..2^16, 3^6..3^10, 2^28 bits): worst chi-square z = %.2f at q=%d (max residue |z| %.2f)' % worst)
# Welch periodogram on 2^28 bits, segment 2^20
S = 1 << 20; segs = M // S
P = np.zeros(S // 2 + 1)
X = 1 - 2 * E
for i in range(segs):
    P += np.abs(np.fft.rfft(X[i * S:(i + 1) * S]))**2
P /= segs * S
p = P[1:-1]
print('Welch periodogram (%d segments of 2^20): mean %.4f (white noise 1), max %.4f at bin %d, min %.4f; expected max for chi2_%d/%d over %d bins ~ %.3f' % (
    segs, p.mean(), p.max(), int(p.argmax()) + 1, p.min(), 2 * segs, 2 * segs, len(p), 1 + math.sqrt(2 / (2 * segs)) * math.sqrt(2 * math.log(len(p)))))
# conditional mean of e_n on the leading-digit phase frac(n log2(3/2) + log2 c)
c = 9.5083155098417066
ph = np.mod(np.arange(M, dtype=np.float64) * math.log2(1.5) + math.log2(c), 1.0)
bins = (ph * 64).astype(int); s = np.bincount(bins, weights=E, minlength=64); n = np.bincount(bins, minlength=64)
z = (s - n / 2) / np.sqrt(n / 4)
print('e_n by leading-digit phase (64 bins): max |z| = %.2f, chi2 = %.1f (dof 64)' % (np.abs(z).max(), (z**2).sum()))
