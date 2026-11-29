import sys; sys.path.insert(0, '.')
import topsim
N = 114817814715809; THR = 2.5e10     # product output above ~200 GB = out of core
for top in [None, [0.5], [0.631], [0.55], [0.45], [0.4], [0.631, 0.5], [0.6, 0.45], [0.5, 0.6], [0.5, 0.4], [0.55, 0.55]]:
    ob, prods, nd = topsim.run(N, 0.5, trunc_bits=64, top=top)
    tot, big = topsim.disk(prods, THR)
    print(f"top splits {top}: total {tot*8/1e12:8.1f} TB product output, out-of-core {big*8/1e12:7.1f} TB")
