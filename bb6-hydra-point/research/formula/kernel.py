# Automaticity / regularity tests: the b-kernel {(e_{b^a n + r})_{n<L} : 0<=a<=A, 0<=r<b^a}.
# A b-automatic sequence has finitely many distinct kernel elements; a b-regular (over GF(2) or Q) one has a
# kernel spanning a finite-dimensional space.  Random data: all distinct, full rank.
import numpy as np, sys
def load(path, n):
    b = np.fromfile(path, dtype=np.uint8, count=(n + 7) // 8)
    return np.unpackbits(b, bitorder='little')[:n]
def gf2_rank(rows):
    piv = {}; r = 0
    for v in rows:
        while v:
            h = v.bit_length() - 1
            if h in piv: v ^= piv[h]
            else: piv[h] = v; r += 1; break
    return r
path = sys.argv[1] if len(sys.argv) > 1 else 'par_2e30.bits'
for b, A in ((2, 11), (3, 7), (5, 5), (6, 4)):
    L = 4096
    need = b**A * L + b**A
    e = load(path, need)
    rows = []; distinct = set(); print('base %d, depth <= %d, prefix length %d' % (b, A, L))
    for a in range(A + 1):
        for r in range(b**a):
            s = e[r: r + b**a * L: b**a][:L]
            distinct.add(s.tobytes())
            rows.append(int.from_bytes(np.packbits(s).tobytes(), 'big'))
        print('  depth %2d: kernel elements %5d, distinct %5d, GF(2) rank %5d' % (a, len(rows), len(distinct), gf2_rank(rows)), flush=True)
