#!/usr/bin/env python3
"""The disk part at full size, per depth, at measured rates (DISK lane).

Products come from diskplan.py's walk of the recursion (start = when the node starts, window = the node's chain
time, deadline = when the node's add needs the product). For each product:

  bytes moved per output byte (z = product bytes, a = the node's q, e = transform bytes per output byte):
    cached 3^K transform:  read a + read T(3^K) + (write T(a), read T(a), write T(c), read T(c)) + write z + fix-up
                           = a/z + e + 4 e (1 - phi) + 1 + fx
    no cached transform:   read a, b + write/read T(a), T(b) + write/read T(c) + write z + fix-up
                           = 1 + 2e (1 - phi_b) + 4e (1 - phi_a) + 1 + fx
  phi = the share of a transform store held in RAM (its RAM allowance at that depth / its size); RAM goes to T(a)
  first (it saves 4 passes per byte), then T(b) (2).
  e = 8 primes x (64 or 50) bits / 176 bits per coefficient, + tile rounding.

  drive time per output byte, pass by pass (passes are sequential inside a product):
      sum over passes of max(reads / R, writes / W) / eff_pass
  R = drives x 3.05 GB/s, W = drives x 1.51 GB/s: reads and writes are separate limits [M i8ge.6xlarge session 1:
  pass 2 moved 222 GB read + 111 GB written in 38.9 s on 2 drives = max(222/6.1, 111/3.0)]; eff_pass measured per
  pass (passes 1-2 at the limit, pass 3 + fix-up at about half, session 1)
  processor time per output byte: cpu_bhat or cpu_plain core-seconds per GB (measured)

Products in flight share the drives and the cores as a fluid: their demands are scaled down together when the sum
passes either limit; each product alone is also capped by its own threads (threads x cpu_eff / cpu per GB). A
product unfinished at its deadline makes the main thread wait (waits delay everything after them).

  disk.py [key=value ...]   (DEFAULTS below; sigma = chain ns/step)
"""
import sys, math
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import diskplan as dp
import sim

DEFAULTS = dict(
    N=114817814715809,         # steps of the run (a rehearsal: 2^40, ...)
    sigma=1.0,                 # chain ns/step (diskplan's windows scale with it)
    drives=16, rd_gbs=3.05, wr_gbs=1.51,    # per drive [M lowlevel/REPORT.md section 3, fio i8ge]
    drive_eff=1.0,             # passes 1-2: fraction of max(r/R, w/W) reached [M i8ge.6xlarge, 24 threads, async packed: 28.97 s vs 28.9, 29.0 vs 28.9]
    eff3=0.54,                 # pass 3 alone [M session 2, edge pages, 24 threads: 24.6 s vs 13.2 ideal; compute and reads in lockstep]
    agg_eff=0.90,              # products in flight together: their summed reads and writes reach this share of R and W [M session 2: 3 at once, 90% of W]
    pack=1,                    # 50-bit residues in the stores
    rowfac=1.0,                # transform rows used / rows needed: 1.10 before products used their own rows (an_max rows) [E full size; M 1.114 at 2^31]
    fx=0.04,                   # fix-up read+write per output byte [M engine LOG 2026-11-09]
    cpu_bhat=20.0, cpu_plain=28.0,  # core-s per GB of output: <= 18.3 [M i8ge.6xlarge, 2^31 x 2^31, stores in RAM, 8 threads CPU-bound] x 1.1 for the longer full-size transforms [E]; plain = 1.4x (a second forward transform) [E]
    cpu_eff=1.0,               # share of a product's thread time spent computing (the cpu figure is already per wall-second of threads)
    threads=24,                # threads per product
    cores=120,                 # cores the disk products may use alongside the chain
    bhat_from=3,               # depths >= this use the cached 3^K transform
    ram_gb='',                 # RAM for transform stores per depth (GB), e.g. '9:203,8:406'; curve=1 for the trade
    ooc_min=2, ooc_max=9,
    buf_gb=0.57,               # per-thread buffers of a product (GB) [M i8ge.6xlarge: RSS 4.6 GB / 8 threads, 13.2 / 24, -mem 1 at 2^31]; full size with 256 KB tiles: 4.3 [M certificate lane]
    engine_gb=600.0,           # RAM of the in-RAM levels (depths >= 10, products in flight) [C engine README]
    ram_need='',               # per-depth RAM of one product (GB), e.g. '2:83,3:66' from hydra -plan's need column; else threads x buf_gb
    ram_budget=0,              # GB for the products' RAM (-XB): a product waits until it fits (0 = none)
    curve=0,                   # 1: print the RAM-for-stores trade curve instead of one configuration
    # levers not built yet [E]:
    drop_pow=0,                # 1: a cached depth's power is truncated once its transform is cached (first product there)
    punch=0,                   # 1: the q part of a first child (~0.6 of it) is punched out halfway through its sibling's window
    split2=1, split3=1,        # depth 2 / 3 products in k pieces of the power, one at a time: stores / ~k, work (k q + P) / (q + P)
)

def e_of(p):
    return 8 * (50 if p['pack'] else 64) / 176 * 1.005 * p['rowfac']

def az_by_depth():
    ob, prods, nd = sim.run(114817814715809, 0.5, trunc_bits=2)
    A, Z = {}, {}
    for (d, a, b), c in prods.items():
        A[d] = A.get(d, 0) + a * c; Z[d] = Z.get(d, 0) + (a + b) * c
    return {d: A[d] / Z[d] for d in Z}

def passes(p, d, zb, az, ram):
    """[(reads, writes, eff)] per output byte, per pass, and cpu core-s per byte, for one product at depth d"""
    e = e_of(p); T = e * zb; f = p['fx'] / 2
    if d >= p['bhat_from']:
        q = 1 - (min(1.0, ram / T) if T else 1.0)
        ps = [(az, e * q, p['drive_eff']), (e * q + e, e * q, p['drive_eff']), (e * q + f, 1 + f, p['eff3'])]
        cpu = p['cpu_bhat']
    else:
        qa = 1 - min(1.0, ram / T); qb = 1 - min(1.0, max(0.0, ram - T) / T)
        ps = [(az, e * qa, p['drive_eff']), (1 - az, e * qb, p['drive_eff']), (e * qa + e * qb, e * qa, p['drive_eff']), (e * qa + f, 1 + f, p['eff3'])]
        cpu = p['cpu_plain']
    return ps, cpu

def per_byte(p, d, zb, az, ram):
    ps, cpu = passes(p, d, zb, az, ram)
    return sum(r + w for r, w, _ in ps), sum(w for _, w, _ in ps), cpu

def run(p):
    ramd = {int(k): float(v) * 1e9 for k, v in (x.split(':') for x in str(p['ram_gb']).split(',') if x)}
    bw_eff = p['drives'] * p['rd_gbs']
    # the walk (sizes, node start and end times); the -U queue is simulated below with the products' real speed
    r = dp.run(dict(dp.P, N=int(p['N']), sigma=p['sigma'], DD=int(p['ooc_max']) + 1, e=e_of(p), bhat_from=p['bhat_from'], f_io=13.0, bw=bw_eff,
                    store_tb=0.0))
    az = az_by_depth()
    BWt = p['drives'] * p['rd_gbs'] * 1e9; BWw = p['drives'] * p['wr_gbs'] * 1e9
    U = p.get('store_tb', 60.0) * 1e12
    prods = []
    for pr in r['prods']:
        st, dur, T, d, zb, store, tb, tend = pr
        if zb <= 0 or not (p['ooc_min'] <= d <= p['ooc_max']): continue
        ps, cpu = passes(p, d, zb, az.get(d, 0.45), ramd.get(d, 0.0))
        io = sum(r_ + w for r_, w, _ in ps); wr = sum(w for _, w, _ in ps)
        tau = sum(max(r_ / BWt, w / BWw) / ef for r_, w, ef in ps)   # a product alone: passes in sequence
        c = cpu / 1e9                                    # core-seconds per output byte
        alone = min(1 / tau, p['threads'] * p['cpu_eff'] / c)   # output bytes/s alone
        rd = io - wr
        e = e_of(p); Tst = e * zb * (1 if d >= p['bhat_from'] else 2)
        k = int(p['split2'] if d == 2 else p['split3'] if d == 3 else 1)
        if k > 1:                                        # pieces q x P_j, one at a time
            q = az.get(d, 0.45) * zb; P_ = zb - q
            Tst = e * (q + P_ / k) * (1 if d >= p['bhat_from'] else 2); zb_work = k * q + P_
        else: zb_work = zb
        ramst = min(ramd.get(d, 0.0), Tst)
        rn = {int(k): float(v) * 1e9 for k, v in (x.split(':') for x in str(p['ram_need']).split(',') if x)}
        ram = rn.get(d, p['threads'] * p['buf_gb'] * 1e9) + ramst
        prods.append(dict(st=st, d=d, zb=zb_work, tb=tb, tend=tend, store=Tst - ramst, tau=max(rd / (BWt * p['agg_eff']), wr / (BWw * p['agg_eff'])),
                          rdb=rd / (BWt * p['agg_eff']), wrb=wr / (BWw * p['agg_eff']), c=c, alone=alone, io=io, wr=wr, ram=ram))
    prods.sort(key=lambda x: x['st'])
    # fluid: active products, each at alone * f, f = min(1, R/sum reads, W/sum writes, cores/sum cpu); a product waits
    # for the -U budget (unless nothing else holds it, or its node's deadline has come)
    shift = 0.0; wall = 0.0; i = 0; act = []; pend = []; waits = 0.0; rpk = 0.0; dev = []; held = 0.0; forced = 0
    bind = {}; nact = {}; cbusy = [0.0]          # time by binding limit; time by products in flight; core-seconds of the products
    def rates(why=None):
        if not act: return 0
        sr = sum(a['alone'] * a['rdb'] for a in act); sw = sum(a['alone'] * a['wrb'] for a in act); sc = sum(a['alone'] * a['c'] for a in act)
        lim = [(1.0, 'own threads'), (1 / sr if sr else 1, 'drive reads'), (1 / sw if sw else 1, 'drive writes'), (p['cores'] / sc if sc else 1, 'cores')]
        f, w = min(lim)
        if why is not None: why.append(w); why.append(sc * f)
        return f
    def start(x):
        nonlocal held, rpk
        x['rem'] = x['zb']; x['start'] = wall; act.append(x); held += x['store']; dev.append((wall, x['store'], 'stores d%d' % x['d']))
        rpk = max(rpk, sum(a['ram'] for a in act))
    RB = p['ram_budget'] * 1e9
    def fits(x): return (U <= 0 or not act or held + x['store'] <= U) and (RB <= 0 or not act or sum(a['ram'] for a in act) + x['ram'] <= RB)
    while i < len(prods) or act or pend:
        why = []; f = rates(why)
        tn_start = prods[i]['st'] + shift if i < len(prods) else math.inf
        tc = min((wall + a['rem'] / (a['alone'] * f) for a in act), default=math.inf)
        tdl = min((a['tend'] + shift for a in act + pend), default=math.inf)
        tn = min(tn_start, tc, tdl)
        for a in act: a['rem'] -= a['alone'] * f * (tn - wall)
        if act and tn > wall:
            ph = min(3, int(4 * wall / max(1.0, r['tot'])))
            bind[(ph, why[0])] = bind.get((ph, why[0]), 0) + (tn - wall); nact[len(act)] = nact.get(len(act), 0) + (tn - wall); cbusy[0] += why[1] * (tn - wall)
        wall = tn
        if tn == tdl and tdl < tc and tdl <= tn_start:   # the main thread reaches a node whose product is not done
            a = min(act + pend, key=lambda a: a['tend'])
            if a in pend:
                if RB > 0 and act and sum(b['ram'] for b in act) + a['ram'] > RB:   # RAM first: wait for the next product to finish
                    tnext = min(wall + b['rem'] / (b['alone'] * f) for b in act); need = tnext - wall
                    for b in act: b['rem'] -= b['alone'] * f * need
                    wall = tnext; shift += need; waits += need; a['wait'] = a.get('wait', 0) + need
                    for b in [b for b in act if b['rem'] <= 1e6]:
                        act.remove(b); b['done'] = wall; held -= b['store']; dev.append((wall, -b['store'], 'stores d%d' % b['d']))
                        dev.append((wall, b['tb'], 'T')); dev.append((max(wall, b['tend'] + shift), -b['tb'], 'T'))
                    continue
                pend.remove(a); start(a); forced += 1; continue
            need = a['rem'] / (a['alone'] * f)
            for b in act: b['rem'] -= b['alone'] * f * need
            wall += need; shift += need; waits += need; a['wait'] = a.get('wait', 0) + need
            continue
        if tn == tc:
            for a in [a for a in act if a['rem'] <= 1e6]:
                act.remove(a); a['done'] = wall; held -= a['store']; dev.append((wall, -a['store'], 'stores d%d' % a['d']))
                dev.append((wall, a['tb'], 'T')); dev.append((max(wall, a['tend'] + shift), -a['tb'], 'T'))     # the result, until its add
            while pend and fits(pend[0]): start(pend.pop(0))
            continue
        x = prods[i]; i += 1
        if fits(x) and not pend: start(x)
        else: pend.append(x)
    # peak disk: the simulated stores and held results + the walk's other live data (first children held, powers, cached transforms)
    first = {}
    for x in prods: first[x['d']] = min(first.get(x['d'], 1e300), x['start'])
    ev = []
    for e_ in r['ev']:
        t, b, k = e_[:3]
        if k in ('stores', 'T'): continue
        if k[0] == 'P' and k[1:].isdigit():
            dd = int(k[1:]); k = 'P'
            if p['drop_pow'] and dd >= p['bhat_from'] and dd in first and b < 0: t = first[dd]   # dropped at its first product
        ev.append((t, b, k))
    if p['punch']:                                       # first children: q (0.6) released halfway through the hold
        A = [e_ for e_ in ev if e_[2] == 'A (first child, held)']
        ev = [e_ for e_ in ev if e_[2] != 'A (first child, held)']
        st_ = {}
        for t, b, k in sorted(A):
            if b > 0: st_.setdefault(b, []).append(t)
            else:
                t0 = st_[-b].pop(0); ev += [(t0, -b, k), (t0 + 0.5 * (t - t0), 0.6 * b, k), (t, -0.4 * -b, k)]
    ev += dev
    ev.sort(key=lambda x: (x[0], x[1])); cur = 0.0; dpk = 0.0; dpk_t = 0.0; kinds = {}; mix = {}
    for t, b, k in ev:
        cur += b; kinds[k] = kinds.get(k, 0.0) + b
        if cur > dpk: dpk, dpk_t, mix = cur, t, dict(kinds)
    per = {}
    for x in prods:
        e = per.setdefault(x['d'], dict(n=0, z=0, io=0, wr=0, busy=0, alone=0, dur=0, win=1e300, slack=1e300, wait=0))
        e['n'] += 1; e['z'] += x['zb']; e['io'] += x['io'] * x['zb']; e['wr'] += x['wr'] * x['zb']
        e['busy'] += x['zb'] * x['tau']
        e['alone'] = max(e['alone'], x['zb'] / x['alone']); e['dur'] = max(e['dur'], x['done'] - x['start'])
        win = x['tend'] - x['st']; e['win'] = min(e['win'], win); e['slack'] = min(e['slack'], win - (x['done'] - x['start']))
        e['wait'] += x.get('wait', 0)
    r['ram_peak'] = rpk; r['peak'] = dpk; r['peak_t'] = dpk_t; r['forced'] = forced; r['bind'] = bind; r['nact'] = nact; r['cbusy'] = cbusy[0]
    r['mix'] = mix
    return r, per, waits

def curve(p):
    """RAM given to the stores (deepest depths first, whole stores) against drive time, waits, and the run's peak RAM"""
    az = az_by_depth(); e = e_of(p)
    r0 = dp.run(dict(dp.P, sigma=p['sigma'], DD=p['ooc_max'] + 1))
    need = {}
    for pr in r0['prods']:
        d, zb = pr[3], pr[4]
        if p['ooc_min'] <= d <= p['ooc_max'] and zb > 0: need[d] = max(need.get(d, 0), e * zb * (1 if d >= p['bhat_from'] else 2))
    print(f"RAM for stores, deepest first (chain {p['sigma']} ns/step, {p['threads']:.0f} threads x {p['buf_gb']} GB per product, in-RAM levels {p['engine_gb']:.0f} GB):")
    print("  stores GB  per depth                         B/B   drive-busy d  waits h  run d  peak RAM GB (products+stores / +in-RAM levels)  peak disk TB")
    for tot in [0, 50, 100, 150, 200, 300, 400, 500, 600, 800, 1000]:
        left = tot * 1e9; alloc = {}
        for d in sorted(need, reverse=True):
            g = min(need[d], left); alloc[d] = g; left -= g
        q = dict(p, ram_gb=','.join(f"{d}:{alloc[d]/1e9:.1f}" for d in alloc if alloc[d] > 0))
        r, per, waits = run(q)
        tz = sum(x['z'] for x in per.values()); tio = sum(x['io'] for x in per.values()); tb = sum(x['busy'] for x in per.values())
        desc = ' '.join(f"{d}:{alloc[d]/1e9:.0f}" for d in sorted(alloc, reverse=True) if alloc[d] > 0) or '-'
        print(f"  {tot:9.0f}  {desc:32s} {tio/tz:5.2f} {tb/86400:12.2f} {waits/3600:8.2f} {(r['tot']+waits)/86400:6.2f} {r['ram_peak']/1e9:12.0f} / {r['ram_peak']/1e9 + p['engine_gb']:6.0f} {r['peak']/1e12:30.1f}")

def main():
    p = dict(DEFAULTS)
    for a in sys.argv[1:]:
        k, v = a.split('=', 1); p[k] = v if k in ('ram_gb', 'ram_need') else float(v)
    if p['curve']: curve(p); return
    r, per, waits = run(p)
    H = 3600; D = 86400
    print(f"chain {p['sigma']} ns/step: {r['tot']/D:.2f} days; drives {p["drives"]:.0f} x ({p["rd_gbs"]} r, {p["wr_gbs"]} w) GB/s at {p['drive_eff']:.2f} (pass 3 {p['eff3']:.2f}); "
          f"e {e_of(p):.3f}; cpu {p['cpu_bhat']}/{p['cpu_plain']} core-s/GB; {p['threads']:.0f} threads/product, {p['cores']:.0f} cores; RAM stores {p['ram_gb']} GB")
    print("depth products  out TB  B/B  writes  drive-busy h  largest alone h  longest in flight h  shortest window h  min slack h  waits h")
    tz = tio = tb = 0
    for d in sorted(per):
        e = per[d]; tz += e['z']; tio += e['io']; tb += e['busy']
        print(f"{d:5d} {e['n']:8d} {e['z']/1e12:7.1f} {e['io']/e['z']:5.2f} {e['wr']/e['z']:6.2f} {e['busy']/H:12.2f} {e['alone']/H:16.2f} {e['dur']/H:20.3f} {e['win']/H:18.3f} {e['slack']/H:12.3f} {e['wait']/H:8.3f}")
    print(f"disk part: {tz/1e12:.0f} TB of products, {tio/tz:.2f} disk bytes per output byte, {tio/1e15:.2f} PB moved; "
          f"drive-busy {tb/D:.2f} days; main thread waits {waits/H:.2f} h -> run {(r['tot']+waits)/D:.2f} days")
    print(f"peak RAM of the disk products (buffers + RAM stores in flight): {r['ram_peak']/1e9:.0f} GB; with the in-RAM levels ({p['engine_gb']:.0f} GB): {r['ram_peak']/1e9 + p['engine_gb']:.0f} GB")
    tb_ = sum(r['bind'].values()) or 1
    for ph in range(4):
        row = {k[1]: v for k, v in r['bind'].items() if k[0] == ph}; tot_ = sum(row.values())
        print(f"quarter {ph + 1} of the chain: products in flight {tot_/H:.1f} h of {r['tot']/4/H:.1f} h; limit: " + ', '.join(f"{k} {100*v/tot_:.0f}%" for k, v in sorted(row.items(), key=lambda x: -x[1])) if tot_ else f"quarter {ph + 1}: no products")
    print("products in flight (share of the time any are): " + ', '.join(f"{n}: {100*v/tb_:.0f}%" for n, v in sorted(r['nact'].items())) + f"; cores kept busy by the products {r['cbusy']/tb_:.1f} on average while any run, {r['cbusy']/3600:.0f} core-h in all")
    mix = ', '.join(f"{k} {v/1e12:.1f}" for k, v in sorted(r['mix'].items(), key=lambda x: -x[1]) if v > 0)
    print(f"disk space (stores as simulated, e = {e_of(p):.2f}, cached transforms from depth {p['bhat_from']:.0f}, -U {p.get('store_tb', 60.0):.0f} TB; "
          f"first children, held results, powers, cached transforms from diskplan.py's walk): peak {r['peak']/1e12:.1f} TB at day {r['peak_t']/86400:.2f}; "
          f"{r['forced']} products started past the -U budget at their deadline\n  at the peak: " + ', '.join(f"{k} {v/1e12:.1f}" for k, v in sorted(r['mix'].items(), key=lambda x: -x[1]) if v > 1e9))

if __name__ == "__main__":
    main()
