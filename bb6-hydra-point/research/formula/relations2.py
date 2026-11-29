# c against Mahler-type / automatic / Sturmian series evaluated at z = 2/3 (the base of c's own series).
import cypari2
pari = cypari2.Pari(); pari.allocatemem(4 * 10**9)
D2, D1 = 3000, 1500
pari.set_real_precision(D2 + 30)
pari('cc = ' + open('c_dec.txt').read()[:D2 + 50])
T = 12000  # terms: (2/3)^12000 ~ 10^-2113 ... use enough for D2 digits
T = int(D2 / 0.17609) + 10
pari('z = 2/3.; T = %d' % T)
pari('tm = sum(n = 0, T, (hammingweight(n) % 2) * z^n)')
pari('rs = sum(n = 0, T, (hammingweight(bitand(n, n >> 1)) % 2) * z^n)')
pari('pdb = sum(n = 0, T, (valuation(n + 1, 2) % 2) * z^n)')
pari('lac = sum(k = 0, 14, z^(2^k))')
pari('lac3 = sum(k = 0, 9, z^(3^k))')
pari('al = log(3)/log(2); stl = sum(n = 0, T, (floor((n + 1) * al) - floor(n * al) - 1) * z^n)')
pari('phi = (1 + sqrt(5))/2; stg = sum(n = 0, T, (floor((n + 1) / phi) - floor(n / phi)) * z^n)')
pari('K3 = my(x = 2); for(i = 1, 20000, x = (3*x)\\2); x * 2.^20000 / 3^20000')
def lin(name, vec):
    out = []
    vfull = pari('[' + vec + ']')
    for D in (D1, D2):
        rel = pari.lindep(pari.precision(vfull, D)); h = max(abs(int(t)) for t in rel); out.append((len(str(h)), [str(t) for t in rel]))
    n = len(vfull)
    print('%-40s n=%2d log10|coef| %4d @%d, %4d @%d  (generic ~%d, ~%d)  %s' % (name, n, out[0][0], D1, out[1][0], D2, 0.8 * D1 / n, 0.8 * D2 / n, 'STABLE' if out[0][1] == out[1][1] else 'none'), flush=True)
for name, vec in [('c,1,Thue-Morse(2/3)', 'cc,1,tm'), ('c,1,Rudin-Shapiro(2/3)', 'cc,1,rs'), ('c,1,period-doubling(2/3)', 'cc,1,pdb'),
                  ('c,1,sum z^(2^k)', 'cc,1,lac'), ('c,1,sum z^(3^k)', 'cc,1,lac3'), ('c,1,Sturmian log2 3 (2/3)', 'cc,1,stl'),
                  ('c,1,Sturmian golden (2/3)', 'cc,1,stg'), ('c,1,all seven', 'cc,1,tm,rs,pdb,lac,lac3,stl,stg'),
                  ('c,1,K3,tm,stl,lac', 'cc,1,K3,tm,stl,lac')]:
    lin(name, vec)
