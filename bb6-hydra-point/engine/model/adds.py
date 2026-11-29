import math
L3, L15 = math.log2(3), math.log2(1.5)
N = 114817814715809; K0, rem = divmod(N, 64); DD = 10
split = lambda K: max(1, min(K - 1, K // 2))
C = dict(prod_out=0, add_rd=0, add_wr=0, load=0, store=0, seg=0)
PD = {}
def A(d, nbits, K, bl, path):
    n = math.ceil(nbits / 64)
    if bl:
        n = min(n, K + bl)
        if bl + 8 >= n + K * L15 + 2: bl = 0
    qn = n - K if n > K else 0; rbits = min(nbits, 64 * K)
    ob_b = B(d, rbits, K, bl, path)
    if qn and d < DD:
        pn = math.ceil(K * L3)
        if bl: pn = min(pn, bl); qn = min(qn, bl)
        zn = qn + pn; tb = 8 * (min(zn, bl) if bl else zn)
        ob = max(ob_b, (nbits - 64 * K) + 64 * K * L3) + 1
        if bl: ob = min(ob, 64 * bl)
        C['prod_out'] += 8 * zn; C['add_rd'] += tb + ob_b / 8; C['add_wr'] += ob / 8
        PD[d] = PD.get(d, 0) + 8 * zn
        return ob
    ob = ob_b
    if bl: ob = min(ob, 64 * bl)
    return ob
def B(d, rbits, K, bl, path):
    if d + 1 >= DD:
        ob = rbits + 64 * K * L15
        if bl: ob = min(ob, 64 * bl)
        C['load'] += rbits / 8; C['store'] += ob / 8
        return ob
    k1 = split(K); seg = bl and set(path[1:]) <= {'1'}
    o0 = A(d + 1, rbits, k1, 0 if seg else bl + (K - k1) if bl else 0, path + '0')
    if seg: C['seg'] += o0 / 8
    return A(d + 1, o0, K - k1, bl, path + '1')
A(0, math.log2(10) + rem * L15, K0, 1, 'r')
T = 1e12
for k, v in C.items(): print(f"{k:9s} {v/T:8.1f} TB")
print("product output by depth (TB):", {d: round(v / T, 1) for d, v in sorted(PD.items())})
prod_moved = 3.34e15
add = C['add_rd'] + C['add_wr']; ls = C['load'] + C['store']
print(f"products move {prod_moved/T:.0f} TB (12.97 B per output byte); adds {add/T:.0f} TB = {100*add/prod_moved:.1f}% of that; RAM-subtree load+store {ls/T:.0f} TB; segment checks {C['seg']/T:.0f} TB")
# fused (the product's last pass adds the B part as it writes): no write of T, no read of T in the add; the B read moves into the product
print(f"fused add saves the T write + T read: {2*C['prod_out']/T:.0f} TB of untruncated output (truncated T ~ add's T read {C['add_rd']/T:.0f} TB incl. B)")
