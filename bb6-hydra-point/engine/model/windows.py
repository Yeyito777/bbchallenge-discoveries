#!/usr/bin/env python3
"""Do the disk products still finish inside their windows at a measured per-product speed? Products come from
diskplan.py's walk of the recursion (start = when the node starts, window = the node's chain time, i.e. until the
node's add needs the product). Each product alone runs at s_alone seconds per GB of output (measured, depends on
the thread count); products in flight share the drives as a fluid: each moves io_per_byte bytes per output byte,
and when their summed demand passes the drives' bandwidth all of them slow in proportion. A product that ends after
its window makes the main thread wait; waits delay everything after them (run time = chain + waits).

  windows.py s_alone=2.5 [bw=40 io_per_byte=19.5 ...]
"""
import sys, math
import diskplan as dp

def run(p, s_alone, bw, iob):
    r = dp.run(dict(dp.P, **{k: v for k, v in p.items() if k in dp.P}))
    prods = sorted([(pr[0], pr[4], pr[3], pr[7]) for pr in r['prods'] if pr[4] > 0], key=lambda x: x[0])
    # fluid simulation in chain time, shifted by the accumulated main-thread waits
    shift = 0.0; t = 0.0; act = []    # active: [remaining output bytes, depth, deadline (chain time), idx]
    res = {}; i = 0; waits = 0.0
    pend = list(range(len(prods)))
    # process events in order of chain time; products progress in wall time = chain time + shift
    done = [None] * len(prods); started = [0.0] * len(prods); wait_at = [0.0] * len(prods)
    wall = 0.0
    while i < len(prods) or act:
        nstart = prods[i][0] + shift if i < len(prods) else math.inf
        # rate per active product (bytes of output per second)
        if act:
            alone = 1e9 / s_alone                      # output bytes/s alone
            demand = len(act) * alone * iob
            f = min(1.0, bw * 1e9 / demand) if demand > 0 else 1.0
            rate = alone * f
            # next completion
            tc = wall + min(a[0] for a in act) / rate
            # deadline: the main thread reaches the node end; if a product is unfinished then, main waits
            tdl = min(a[2] + shift for a in act)
        else:
            rate = 0; tc = math.inf; tdl = math.inf
        tn = min(nstart, tc, tdl)
        if act:
            for a in act: a[0] -= rate * (tn - wall)
        wall = tn
        if tn == tdl and tdl < tc and tdl <= nstart:
            # main thread waits until the earliest-deadline product finishes
            a = min(act, key=lambda a: a[2])
            # waiting: chain time frozen, shift grows until a finishes; recompute with time advancing
            need = a[0] / rate
            for b in act: b[0] -= rate * need
            wall += need; shift += need; waits += need; wait_at[a[3]] += need
            continue
        if tn == tc:
            fin = [a for a in act if a[0] <= 1e-3 * 1e9]
            for a in fin:
                act.remove(a); done[a[3]] = wall
            continue
        st, zb, d, tend = prods[i]
        act.append([zb, d, tend, i]); started[i] = wall; i += 1
    per = {}
    for k, (st, zb, d, tend) in enumerate(prods):
        T = tend - st
        dur = done[k] - started[k]
        e = per.setdefault(d, dict(n=0, alone=0, dur=0, win=1e300, slack=1e300))
        e['n'] += 1; e['alone'] = max(e['alone'], zb / 1e9 * s_alone); e['dur'] = max(e['dur'], dur)
        e['win'] = min(e['win'], T) if zb > 0 else e['win']; e['slack'] = min(e['slack'], T - dur); e['wait'] = e.get('wait', 0) + wait_at[k]
    return r, per, waits

def main():
    p = dict(s_alone=2.5, bw=40.0, io_per_byte=19.5, store_tb=40.0, put_gbs=0.0)
    for a in sys.argv[1:]:
        k, v = a.split('='); p[k] = float(v)
    r, per, waits = run(p, p['s_alone'], p['bw'], p['io_per_byte'])
    H = 3600
    print(f"s_alone {p['s_alone']} s/GB, drives {p['bw']} GB/s, {p['io_per_byte']} disk bytes per output byte")
    print("depth  products  largest alone h  longest in flight h  shortest window h  min slack h  main waits h")
    for d in sorted(per):
        e = per[d]
        print(f"{d:5d} {e['n']:9d} {e['alone']/H:16.2f} {e['dur']/H:20.2f} {e['win']/H:18.2f} {e['slack']/H:12.2f} {e.get('wait',0)/H:13.2f}")
    print(f"chain {r['tot']/86400:.2f} days; main thread waits {waits/H:.2f} h -> run {(r['tot']+waits)/86400:.2f} days")

if __name__ == "__main__":
    main()
