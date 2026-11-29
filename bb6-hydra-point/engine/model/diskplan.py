#!/usr/bin/env python3
"""Dry run of the full-size disk plan: the disk level of hydra.c's recursion in execution order, with sizes from the
same rules as the engine (limb-aligned halving, truncation to the last bits) and times from the measured chain
speed and out-of-core multiply throughput. Tracks every byte on the drives over time:
  node outputs (A), subtree outputs (B), products (T), disk powers (P, truncated where only truncated nodes use them),
  the multiply's transform store for each product in flight, and cached 3^K transforms (bhat) for chosen depths.
Reports the peak against the box, the checkpoint (manifest live set) over time, data churn, and the spot-reclaim
trade-off for the off-box copy.

  diskplan.py [key=value ...]     defaults below; sizes in TB = 1e12 bytes
"""
import math, sys

P = dict(
    N=114817814715809, x0=10, bl=1,      # truncated run: H^N(x0) mod 2^64
    DD=10,                               # disk depths 0..DD-1 (RAMK = K at depth DD); the depth DD-1 subtree runs in RAM
    sigma=2.16 * 1.14,                   # ns/step for the chain incl. disk-mode overhead [M-based, README]
    f_io=17.0, bw=27.4,                  # disk bytes per product byte, achieved GB/s [M i8ge.48xlarge]
    e=2.91 * 1.05,                       # transform store bytes per product byte (8 primes x 64 / 176 bits, + row rounding)
    bhat_from=5,                         # cache 3^K transforms at depths >= this (-H budget chooses this in the engine)
    disk_tb=110.0, margin=0.10,          # usable instance store (16 x ~6.9 TB after XFS), safety margin
    s3_gbs=5.0,                          # off-box copy bandwidth, assumed (not measured)
    store_tb=0.0,
    shrink=0,                            # (not built) after its segment check, a whole first child keeps only the limbs the second reads
    seg=1,                               # certificate segments (-Z with -b): whole first children on the right edge                        # -U budget for transform stores (0 = none): products queue for it
    s3_usd_gbmo=0.022,                   # S3 Standard eu-north-1, 50-500 TB tier [pricing API 2026-11-09]
    put_gbs=7.0, get_gbs=5.75,            # off-box copy rates, 64 PUT streams / 128 GETs to drives [M s3bench i8ge.12xlarge]
    round_s=3.0, stream_gbs=0.116, drives=16, verify_min=15.0, subtree_min=9.0,   # round overhead, one PUT stream [M i8ge.12xlarge]
    boot_h=0.5,                          # replacement box: launch + bootstrap + start, hours
)
L3, L15 = math.log2(3), math.log2(1.5)


def run(p):
    N = p['N']; K0, rem = divmod(N, 64)
    sig = p['sigma'] * 1e-9
    ev = []            # (time_s, +/-bytes, kind)
    prods = []         # (start, dur, window, depth, bytes)
    churn = [0.0]      # bytes of dnums written
    split = lambda K: max(1, min(K - 1, K // 2))
    pmax = {}          # depth -> (K, low limbs needed or 0 = all) for powers

    ents = []         # checkpoint entries (t0, t1, bytes): what the off-box copy has to hold
    def live(t0, t1, b, kind):
        ev.append((t0, b, kind)); ev.append((t1, -b, kind))
        if kind not in ('stores', 'bhat') and t1 > t0: ents.append((t0, t1, b))

    def A(d, nbits, K, bl, t0, path):
        n = math.ceil(nbits / 64)
        if bl:
            n = min(n, K + bl)
            if bl + 8 >= n + K * L15 + 2: bl = 0
        T = 64 * K * sig                     # the node's chain time
        qn = n - K if n > K else 0
        rbits = min(nbits, 64 * K)
        ob_b, t_b = B(d, rbits, K, bl, t0, path)   # subtree output (bits), its end time
        tend = t0 + T
        if qn and d < p['DD']:
            pn = math.ceil(K * L3);
            if bl: pn = min(pn, bl); qn = min(qn, bl)
            w = pmax.get(d, (K, -1))
            pmax[d] = (K, 0 if (not bl or w[1] == 0) else max(bl, w[1]))
            zn = qn + pn; zb = 8 * zn
            dur = zb * p['f_io'] / (p['bw'] * 1e9)
            store = p['e'] * zb * (1 if d >= p['bhat_from'] else 2)   # SA (+ SB unless 3^K's transform is cached)
            tb = 8 * (min(zn, bl) if bl else zn)
            prods.append([t0, dur, T, d, zb, store, tb, tend]); churn[0] += tb
            ob = max(ob_b, (nbits - 64 * K) + 64 * K * L3) + 1
        else:
            ob = ob_b
        if bl: ob = min(ob, 64 * bl)
        return ob, tend

    def B(d, rbits, K, bl, t0, path):
        T = 64 * K * sig
        if d + 1 >= p['DD']:                 # whole subtree in RAM; output stored at its end
            ob = rbits + 64 * K * L15
            if bl: ob = min(ob, 64 * bl)
            return ob, t0 + T
        k1 = split(K)
        seg = p['seg'] and bl and set(path[1:]) <= {'1'}          # certificate segments: whole first child on the right edge
        o0, t1 = A(d + 1, rbits, k1, 0 if seg else bl + (K - k1) if bl else 0, t0, path + '0')
        b0 = o0 / 8
        if seg and p['shrink']: b0 = min(o0, 64 * (K - k1 + bl)) / 8   # checked: keep only what the second child reads
        o1, t2 = A(d + 1, o0, K - k1, bl, t1, path + '1')
        live(t1, t2, b0, 'A (first child, held)'); churn[0] += b0
        return o1, t2

    A(0, math.log2(p['x0']) + rem * L15, K0, p['bl'], 0.0, 'r')
    # transform stores, with the -U budget: a product starts when its store fits (or nothing else holds the budget)
    S = p['store_tb'] * 1e12; act = []; late = 0.0
    for pr in sorted(prods, key=lambda x: x[0]):
        t0, dur, T, d, zb, store, tb, tend = pr
        st = t0
        if S > 0:
            while True:
                act = [a for a in act if a[0] > st]
                if not act or sum(a[1] for a in act) + store <= S: break
                st = min(a[0] for a in act)
        act.append((st + dur, store))
        live(st, st + dur, store, 'stores')
        end = st + dur
        late = max(late, end - tend)
        live(min(end, tend), tend, tb, 'T')
        pr[0] = st
    # node outputs handed up (B results) live only across the parent's add; folded into T/A above approximately.
    # disk powers: built at the start, live for the run
    tot = max(t for t, _, _ in ev)
    powtb = 0.0
    for d, (K, Lneed) in pmax.items():
        pb = 8 * (math.ceil(K * L3) if Lneed == 0 else min(Lneed, math.ceil(K * L3)))
        live(0, tot, pb, 'P%d' % d); powtb += pb     # labelled by depth (models that drop powers)
    # cached transforms of 3^K, from first use at that depth to the end
    first = {}
    for (t0, dur, T, d, zb, *_) in prods:            # built at the first product, sized for the largest (an_max)
        if d >= p['bhat_from']: first[d] = (min(t0, first[d][0]), max(zb, first[d][1])) if d in first else (t0, zb)
    for d, (t0, zb) in first.items():
        live(t0, tot, p['e'] * zb, 'bhat')
    ev.sort(key=lambda x: (x[0], x[1]))
    cur = {}; peak = 0; peak_t = 0; peak_mix = {}; ck_peak = 0; ck_int = 0; tl = 0; ck = 0
    for t, b, k in ev:
        ck_int += ck * (t - tl); tl = t
        cur[k] = cur.get(k, 0) + b
        s = sum(cur.values())
        ck = sum(v for kk, v in cur.items() if kk not in ('stores', 'bhat'))
        ck_peak = max(ck_peak, ck)
        if s > peak: peak, peak_t, peak_mix = s, t, dict(cur)
    worst = max(prods, key=lambda x: x[1] / x[2])[:5]
    return dict(ev=ev, late=late, tot=tot, peak=peak, peak_t=peak_t, mix=peak_mix, ck_peak=ck_peak, powtb=powtb, prods=prods,
                churn=churn[0], worst=worst, ents=ents, ck_avg=ck_int / tot)


def copy(p, ents, tot):
    """the off-box copy, rounds back to back: snapshot the live entries, upload those not stored yet at put_gbs,
    commit. Returns staleness (time since the snapshot of the last committed round) and restore figures."""
    R = p['put_gbs'] * 1e9; ndrv = p['drives']; G = 4 << 30
    objs = lambda b: ndrv * math.ceil(b / ndrv / G)
    ents = sorted(ents)
    stored = set(); t = 0.0; rounds = []; up = 0.0; i0 = 0
    while t < tot:
        S = [k for k in range(i0, len(ents)) if ents[k][0] <= t < ents[k][1]]
        while i0 < len(ents) and ents[i0][1] <= t: i0 += 1
        new = [k for k in S if k not in stored]
        nb = sum(ents[k][2] for k in new)
        # chunks go up in parallel at put_gbs in all; one stream moves 0.116 GB/s [M], so a round takes at least
        # its largest chunk's time (a piece is an entry's share of one drive, cut at 4 GiB)
        big = max((min(G, ents[k][2] / ndrv) for k in new), default=0)
        dur = max(nb / R, big / (p['stream_gbs'] * 1e9)) + p['round_s']
        prev = rounds[-1][3] if rounds else set()
        pool = sum(objs(ents[k][2]) for k in prev) + sum(objs(ents[k][2]) for k in new)
        held = 0.0; cum = 0.0                                   # new entries the engine deletes before their upload ends
        for k in new:                                           # stay on the drives through their snapshot link
            cum += ents[k][2]
            if ents[k][1] < t + cum / R: held += ents[k][2]
        rounds.append((t, t + dur, sum(ents[k][2] for k in S), set(S), pool, held, nb))
        stored.update(new); up += nb; t += max(dur, p['round_s'])
    # staleness at time x = x - snapshot time of the last round committed by x (before the first commit: x)
    st_int = 0.0; worst = 0.0; last_s = 0.0; last_c = 0.0
    for (ts, tc, *_ ) in rounds:
        a, b = last_c, min(tc, tot)                     # over [a, b) the committed snapshot is last_s
        st_int += ((a - last_s) + (b - last_s)) / 2 * (b - a); worst = max(worst, b - last_s)
        last_s, last_c = ts, tc
    restore = max(r[2] for r in rounds) / (p['get_gbs'] * 1e9); restore_avg = sum(r[2] * (r[1] - r[0]) for r in rounds) / tot / (p['get_gbs'] * 1e9)
    return dict(n=len(rounds), avg=st_int / tot, worst=worst, round_avg=sum(r[1] - r[0] for r in rounds) / len(rounds),
                round_max=max(r[1] - r[0] for r in rounds), pool=max(r[4] for r in rounds), held=max(r[5] for r in rounds),
                up=up, restore=restore, restore_avg=restore_avg)


def main():
    p = dict(P)
    for a in sys.argv[1:]:
        k, v = a.split('='); p[k] = type(P[k])(float(v))
    r = run(p); TB = 1e12; d = 86400
    print(f"run {r['tot']/d:.2f} days; {len(r['prods'])} disk products; disk powers {r['powtb']/TB:.2f} TB")
    print(f"peak disk {r['peak']/TB:.1f} TB at day {r['peak_t']/d:.2f} (usable {p['disk_tb']} TB, {100*p['margin']:.0f}% margin -> "
          f"{p['disk_tb']*(1-p['margin']):.0f} TB): " + ", ".join(f"{k} {v/TB:.1f}" for k, v in sorted(r['mix'].items(), key=lambda x: -x[1]) if v > 0))
    s, dur, T, dd, zb = r['worst']
    print(f"tightest product window: depth {dd}, {zb/TB:.2f} TB product, {dur/3600:.2f} h of disk in a {T/3600:.2f} h window; "
          f"worst product end past its node's end (main waits): {max(r['late'],0)/3600:.2f} h")
    print(f"checkpoint live set (manifest) peak {r['ck_peak']/TB:.1f} TB; dnum bytes written over the run {r['churn']/TB:.0f} TB "
          f"= {r['churn']/TB/(r['tot']/3600):.2f} TB/h")
    # spot reclaim: copy off-box continuously (bounded by bandwidth), lose the work since the last complete copy
    up = r['ck_peak'] / (p['s3_gbs'] * 1e9) / 3600               # hours to (re)upload or restore the whole live set
    rate = (r['churn'] / r['tot']) / (p['s3_gbs'] * 1e9)          # fraction of copy bandwidth new data needs
    if p['put_gbs'] > 0:
        c = copy(p, r['ents'], r['tot'])
        print(f"off-box copy, rounds back to back at {p['put_gbs']} GB/s up / {p['get_gbs']} GB/s down: {c['n']} rounds, "
              f"round avg {c['round_avg']/60:.1f} min / max {c['round_max']/60:.1f} min; {c['up']/TB:.0f} TB uploaded "
              f"(avg {c['up']/r['tot']/1e9:.2f} GB/s); pool {c['pool']} objects; snapshot links hold up to {c['held']/TB:.1f} TB extra")
        sm = p['subtree_min']
        print(f"  staleness avg {c['avg']/60:.1f} min, worst {c['worst']/60:.1f} min; restore avg {c['restore_avg']/60:.0f} min, "
              f"worst {c['restore']/60:.0f} min; per reclaim lost ~ staleness + the RAM subtree in progress ({sm/2:.0f}/{sm:.0f} min) + "
              f"{p['boot_h']*60:.0f} min relaunch + restore + {p['verify_min']:.0f} min verify = "
              f"avg {(c['avg']/60 + sm/2 + p['boot_h']*60 + c['restore_avg']/60 + p['verify_min'])/60:.1f} h, "
              f"worst {(c['worst']/60 + sm + p['boot_h']*60 + c['restore']/60 + p['verify_min'])/60:.1f} h")
    s3 = 1.15 * r['ck_avg'] / 1e9 * p['s3_usd_gbmo'] * (r['tot'] / (30 * 86400))     # +15%: the previous copy kept until the next commits
    print(f"checkpoint live set average {r['ck_avg']/TB:.1f} TB: off-box storage ~${s3:.0f} for the run at ${p['s3_usd_gbmo']}/GB-month")
    print(f"off-box copy at {p['s3_gbs']} GB/s: new data needs {100*rate:.0f}% of that bandwidth; restoring the largest live set takes {up:.1f} h")
    H = r['tot'] / 3600
    for mtbf in (1, 3, 10, 600):                                  # 600 d: Spot Advisor '<5% a month' for i8ge.48xlarge
        n = H / (mtbf * 24)
        print(f"  MTBF {mtbf:3d} d, no off-box copy: {n:.2f} reclaims expected, each restarts the run: ~{n*(H/2+p['boot_h']):.1f} h lost ({100*n*(H/2+p['boot_h'])/H:.1f}%)")
        for I in ((1, 3, 6) if mtbf < 600 else ()):
            loss = I / 2 + up + p['boot_h']                        # hours lost per reclaim: half an interval + restore + boot
            print(f"  MTBF {mtbf:3d} d, copy every {I} h: {n:.1f} reclaims expected, ~{n*loss:.1f} h lost ({100*n*loss/(r['tot']/3600):.0f}%)")


if __name__ == "__main__":
    main()
