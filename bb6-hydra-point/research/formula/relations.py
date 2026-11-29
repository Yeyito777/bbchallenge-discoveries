# Integer-relation searches for c with PARI/GP (cypari2).  Each test runs at two precisions D1 < D2;
# a true relation of height H shows up at both with the same small coefficients, a spurious one has
# coefficients ~10^(D/n) and changes with the precision.
import cypari2, sys, time
pari = cypari2.Pari(); pari.allocatemem(4 * 10**9)
D2 = 4000; D1 = 2000
cdig = open('c_dec.txt').read()[:D2 + 50]
N_orb = 40000   # orbit constants c(r) good to ~0.585*40000 = 23400 bits = 7000 digits
pari.set_real_precision(D2 + 30)
pari('cc = ' + cdig)
pari('orbc(r) = my(x = r); for(i = 1, %d, x = (3*x)\\2); x * 2.^%d / 3^%d' % (N_orb, N_orb, N_orb))
pari('K3 = orbc(2)')   # Odlyzko-Wilf / Josephus K(3): H-orbit of 2 (A061418) = 1 + G-orbit of 1
print('K3 =', pari('K3')[0:0] if False else str(pari('precision(K3, 30)'))[:40])
def lin(name, vec):
    out = []
    pari.set_real_precision(D2 + 30)
    vfull = pari('[' + vec + ']')
    for D in (D1, D2):
        v = pari.precision(vfull, D)
        rel = pari.lindep(v)
        h = max(abs(int(t)) for t in rel)
        out.append((D, len(v), len(str(h)), [str(t) for t in rel][:6]))
    pari.set_real_precision(D2 + 30)
    same = out[0][3] == out[1][3]
    n = out[0][1]
    print('%-34s n=%2d  log10|coef| at %d digits: %4d (random ~%4d), at %d: %4d (random ~%4d)  %s' % (
        name, n, D1, out[0][2], D1 // n, D2, out[1][2], D2 // n, 'STABLE <-- look' if same else 'spurious'))
    sys.stdout.flush()
tests = [
 ('c, 1', 'cc, 1'),
 ('c, 1, pi', 'cc, 1, Pi'),
 ('c, 1, e', 'cc, 1, exp(1)'),
 ('c, 1, log2, log3', 'cc, 1, log(2), log(3)'),
 ('c, 1, log2/log3', 'cc, 1, log(3)/log(2)'),
 ('c, 1, K3', 'cc, 1, K3'),
 ('c, 1, K3, K3^2, c*K3', 'cc, 1, K3, K3^2, cc*K3'),
 ('c,1,pi,e,log2,log3,z3,G,gamma', 'cc, 1, Pi, exp(1), log(2), log(3), zeta(3), Catalan, Euler'),
 ('c,1,sqrt2,sqrt3,sqrt5,2^(1/3),3^(1/3)', 'cc, 1, sqrt(2), sqrt(3), sqrt(5), 2^(1/3), 3^(1/3)'),
 ('c,1,pi^2,z3,z5,log2^2,log3^2,log2log3', 'cc, 1, Pi^2, zeta(3), zeta(5), log(2)^2, log(3)^2, log(2)*log(3)'),
 ('c,1,G(1/3),G(1/4),pi*log2', 'cc, 1, gamma(1/3), gamma(1/4), Pi*log(2)'),
 ('log c, log2, log3, log5, log7, logpi', 'log(cc), log(2), log(3), log(5), log(7), log(Pi)'),
 ('log c, log2, log3, log K3', 'log(cc), log(2), log(3), log(K3)'),
 ('log(10-c), log2, log3, log5, log7', 'log(10-cc), log(2), log(3), log(5), log(7)'),
 ('c, 1, c(r) for 13 other roots r', 'cc, 1, ' + ', '.join('orbc(%d)' % r for r in (2, 8, 11, 14, 17, 20, 23, 26, 29, 32, 35, 38, 41))),
 ('c,1,c(20),c(11),c(9) (neighbours)', 'cc, 1, orbc(20), orbc(11), orbc(9), orbc(21)'),
]
for name, vec in tests:
    t = time.time(); lin(name, vec)
