# Continued fraction of c: Gauss-Kuzmin frequencies, Khinchin and Levy constants vs the generic values.
import cypari2, math
pari = cypari2.Pari(); pari.allocatemem(6 * 10**9)
D = 300000
pari.set_real_precision(D + 20)
cc = pari(open('c_dec.txt').read()[:D + 2])
cf = pari.contfrac(cc)
a = [int(t) for t in cf][:-50]          # drop the tail that the truncation can spoil
n = len(a) - 1
print('terms', n, 'first 30', a[:31])
from collections import Counter
cnt = Counter(a[1:])
print('k  observed  Gauss-Kuzmin expected')
for k in range(1, 11): print(k, cnt[k], round(n * -math.log2(1 - 1 / (k + 1)**2), 1))
geo = sum(math.log(x) for x in a[1:]) / n
print('Khinchin: geometric mean %.5f (K0 = 2.68545)' % math.exp(geo))
# Levy: denominators q_n^(1/n) -> e^(pi^2/(12 ln 2)) = 3.27582; digits per term = pi^2/(6 ln2 ln10) = 1.03064
print('decimal digits consumed per term %.5f (Levy/Lochs 1.03064)' % (D / n))
print('largest partial quotients', sorted(a[1:])[-8:])
