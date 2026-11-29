# Is c algebraic of small degree/height?  algdep at D digits; a genuine degree-d polynomial of height H
# is found once D > (d+1) log10 H.  For a non-algebraic (to this precision) number the height is ~10^(D/(d+1)).
import cypari2
pari = cypari2.Pari(); pari.allocatemem(4 * 10**9)
D = 4000
pari.set_real_precision(D + 30)
pari('cc = ' + open('c_dec.txt').read()[:D + 50])
for d in (2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32):
    for DD in (D // 2, D):
        p = pari.algdep(pari.precision(pari('cc'), DD), d)
        h = max(abs(int(t)) for t in pari.Vec(p))
        print('deg %2d  D=%4d  log10 height %5d   (expected for a generic number ~%d)' % (d, DD, len(str(h)) - 1, DD // (d + 1)), flush=True)
