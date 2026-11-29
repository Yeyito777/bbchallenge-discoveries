#!/usr/bin/env python3
"""Time and cost model for the hydra point (N = 114,817,814,715,809 steps from x = 10, truncated to the last bits).

Three terms, each from a measurement plus a stated extrapolation:
  chain   in-RAM critical path: N * sigma(N), sigma = measured ns/step at 2^30..2^34 on the box, extrapolated
          linearly in log2 N (it grows ~0.065 ns per doubling on m7a). The work bound (core-seconds / cores) is
          also reported; it is far below the chain on 96-192 cores.
  ooc     out-of-core products (depths whose products do not fit the RAM budget): I/O bytes = f x product bytes,
          summed from model/sim.py's product list, divided by the achieved disk bandwidth.
  overlap the out-of-core products run inside their nodes' windows, concurrently with the in-RAM subtrees, so the
          wall time is about max(chain x slow, ooc) if overlapped and chain + ooc if not.
Usage: estimate.py [key=value ...]  (see DEFAULTS)."""
import sys, math
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import sim

DEFAULTS = dict(
    N=114817814715809,
    trunc=1,            # use the truncated recursion (only the last bits of H^m matter)
    sigma34=2.03,       # ns/step at 2^34 [M i8ge.48xlarge v3, 192 threads]; m7a v2: 3.06
    dsigma=0.013,       # ns/step per doubling [M i8ge.48xlarge 2^34 2.03, 2^36 2.05, 2^37 2.07, 2^38 2.07]
    chain_factor=1.0,   # multiply sigma (e.g. 0.3 for the LOWLEVEL/OPT mid-depth team products, modelled)
    ooc_min_depth=2, ooc_max_depth=9,   # depths done out of core (1.5 TB RAM keeps >= 10 in RAM)
    f_io=22.0,          # disk bytes per product byte [M prototype]; 16 with cached 3^K transform + fused fix-up
    bw=27.4,            # achieved disk GB/s of the multiply [M i8ge.48xlarge, 16 drives, 2^32..2^34 limbs]
    price=2.39,         # $/h
    slow=1.12,          # chain slowdown while out-of-core products run alongside [M i8ge.48xl: 2^36 141 -> 159 s]
)

def run(p):
    N = p['N']
    ob, prods, nd = sim.run(N, 0.5, trunc_bits=2 if p['trunc'] else 0)
    by = {}
    for (d, a, b), c in prods.items(): by[d] = by.get(d, 0) + (a + b) * c
    ooc_limbs = sum(v for d, v in by.items() if p['ooc_min_depth'] <= d <= p['ooc_max_depth'])
    tot_limbs = sum(by.values())
    sigma = (p['sigma34'] + p['dsigma'] * (math.log2(N) - 34)) * p['chain_factor']
    chain = N * sigma * 1e-9
    io = ooc_limbs * 8 * p['f_io']
    ooc = io / (p['bw'] * 1e9)
    return dict(sigma=sigma, chain_s=chain, ooc_TB=ooc_limbs * 8 / 1e12, tot_TB=tot_limbs * 8 / 1e12,
                io_PB=io / 1e15, ooc_s=ooc, overlap_s=max(chain * p['slow'], ooc), serial_s=chain + ooc)

if __name__ == "__main__":
    p = dict(DEFAULTS)
    for a in sys.argv[1:]:
        k, v = a.split('='); p[k] = type(DEFAULTS[k])(float(v)) if k in DEFAULTS else float(v)
    r = run(p)
    d = 86400
    print(f"sigma {r['sigma']:.2f} ns/step -> chain {r['chain_s']/d:.2f} d; product output {r['tot_TB']:.0f} TB, "
          f"out of core {r['ooc_TB']:.0f} TB -> {r['io_PB']:.2f} PB at {p['bw']} GB/s = {r['ooc_s']/d:.2f} d; "
          f"wall {r['overlap_s']/d:.2f} d overlapped (${r['overlap_s']/3600*p['price']:.0f}), "
          f"{r['serial_s']/d:.2f} d serial (${r['serial_s']/3600*p['price']:.0f})")
