# Wall-clock model of the recursion at full N on one box, from per-depth single-thread costs.
# Facts used (see REPORT.md section 1):
#  - each depth d has one product per A-node; products of a depth run in disjoint windows (an A-node's product can
#    start only when the node starts and must end when it ends), so depth d needs tau_d / s_d <= c_chain, where
#    tau_d = single-thread ns per step of all products at that depth and s_d = parallel speedup of one product;
#  - depths below the offload boundary run inline on the chain: c_chain = leaf + sum of their tau.
# tau measured on whale (Ryzen 3600XT, loaded, bench_tau.c, FLINT 3.4 one thread); above 2^16 limbs, 3.3 ns
# (engine -v at 2^28) rising linearly in log2 K to 5.0 ns at 2^39 limbs (HW's 94 -> 140 ns per output limb).
import math
N = 114817814715809
TAU = {1: .478, 2: .262, 4: .180, 8: .200, 16: .378, 32: .526, 64: .927, 128: 1.391, 256: 1.829, 512: 2.541,
       1024: 2.217, 2048: 3.077, 4096: 3.520, 8192: 3.570, 16384: 3.3, 32768: 3.3, 65536: 3.3}
ROUND = {1: .875, 2: .763, 4: .677, 8: .866, 16: 1.072}      # whole chunk of C limbs by passes (ll_A), ns/step
def tau(K):
    if K in TAU: return TAU[K]
    return 3.3 + (5.0 - 3.3) * (math.log2(K) - 16) / (39 - 16)
Ks = [2 ** i for i in range(0, 40)]          # A-node sizes in limbs, binary tree (top ~ N/128 limbs)
Ks = [K for K in Ks if K * 64 * 2 <= N]
def plan(name, inline_C, reuse, smax_small, eff=0.8):
    # inline: a pass kernel for the whole bottom chunk of inline_C limbs, then every depth K >= inline_C offloaded
    c = ROUND[inline_C]
    rows = []; cores = 1; worst = 0
    for K in Ks:
        if K < inline_C: continue
        t = tau(K) * (reuse if K >= 512 else 1.0)
        need = t / c                                 # speedup this depth must reach
        s = min(max(1, math.ceil(need / eff)), smax_small if K < 8192 else 64)
        sp = 1 + (s - 1) * eff
        floor = t / sp
        worst = max(worst, floor); cores += s
        rows.append((K, t, s, floor))
    per_step = max(c, worst)
    return name, c, worst, per_step, cores, per_step * N / 86400e9
for args in [("v1-like: inline<=16 limbs, 1 thread/depth", 16, 1.0, 1),
             ("inline pass kernel C=4, 1 thread/depth", 4, 1.0, 1),
             ("C=4, cached 3^k transforms (x0.75), 1 thr/depth", 4, 0.75, 1),
             ("C=4, cached transforms, up to 4 thr/depth", 4, 0.75, 4),
             ("C=4, cached transforms, up to 8 thr/depth", 4, 0.75, 8)]:
    name, c, worst, ps, cores, days = plan(*args)
    print(f"{name:52s} chain {c:.2f} ns, worst depth {worst:.2f} ns -> {ps:.2f} ns/step, {cores:3d} threads, {days:.2f} days (whale-class cores)")
tot = sum(tau(K) for K in Ks)
print(f"total single-thread work: {tot:.0f} ns/step = {tot * N / 3600e9:.0f} core-hours (x0.75 cached transforms: {(sum(tau(K)*(0.75 if K>=512 else 1) for K in Ks)) * N / 3600e9:.0f})")
