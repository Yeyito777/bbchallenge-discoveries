#!/usr/bin/env python3
"""Tables from pipe/box/bench.sh output: one row per pipebench run (timing build), with the stats build's stage 0 and
busiest-stage figures attached.   python3 -I pipe/box/tab.py results/bench-HOST.txt"""
import re, sys

rows, last = [], None
for line in open(sys.argv[1]):
    m = re.match(r"pipebench S=(\d+) \(need (\d+)\) c=(\d+) mode=(\d+) local0=(\d+) kern=(\d+) pf=(\d+) K=(\d+) n=(\d+): "
                 r"([\d.]+) us/node, ([\d.]+) ns/step, ([\d.]+) us/block; leaf ([\d.]+) us/block, stage product \S+ ([\d.]+) us, short product ([\d.]+) us", line)
    if m:
        S, need, c, mode, l0, kern, pf, K, n = map(int, m.groups()[:9])
        node, nsps, blk, leaf, prod, short = map(float, m.groups()[9:])
        last = dict(S=S, c=c, mode=mode, kern=kern, pf=pf, K=K, n=n, node=node, nsps=nsps, blk=blk, leaf=leaf, prod=prod, short=short)
        rows.append(last); continue
    m = re.match(r"\s+wall ([\d.]+) s, processor ([\d.]+) s \(([\d.]+) cores busy of (\d+) threads\), maxrss ([\d.]+) MB; stages 1..\d+: working ([\d.]+) s, spinning in nodes ([\d.]+) s, between nodes ([\d.]+) s, napping ([\d.]+) s; core-ns per step \(S threads\) ([\d.]+), \(processor\) ([\d.]+)", line)
    if m and last:
        g = list(map(float, m.groups()))
        last.update(wall=g[0], cpu=g[1], cores=g[2], rss=g[4], work=g[5], spin=g[6] + g[7], nap=g[8], cns=g[9], pns=g[10]); continue
    m = re.match(r"\s+stage 0: busy ([\d.]+)% \(leaf ([\d.]+)%\), waiting ([\d.]+)%; per block busy ([\d.]+) us, leaf ([\d.]+) us, wait ([\d.]+) us", line)
    if m and last:
        last["s0"] = tuple(map(float, m.groups()))
        last["stats"] = True; continue
    m = re.match(r"\s+stage busy%:(.*)", line)
    if m and last:
        v = [(int(a), float(b)) for a, b in (x.split(":") for x in m.group(1).split())]
        last["busy"] = v; continue
    if line.startswith("placement"):
        rows.append({"placement": line.split()[1]})

def key(r): return (r["c"], r["K"], r["n"], r["mode"], r["kern"], r["pf"])
timing = {}
stats = {}
for r in rows:
    if "placement" in r: continue
    (stats if r.get("stats") else timing).setdefault(key(r), r)
print("| c | K | n | S | mode | kern | pf | ns/step | core-ns/step (S thr) | processor ns/step | cores busy | stages working % | leaf us/block | prod us | stage 0 busy/block us | stage 0 wait/block us | busiest stage |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
for k, r in timing.items():
    s = stats.get(k, {})
    s0 = s.get("s0")
    busy = max(s.get("busy", [(0, 0)]), key=lambda x: x[1])
    wk = 100 * r['work'] / (r['wall'] * (r['S'] - 1)) if r.get('wall') and r['S'] > 1 else 0
    print(f"| {r['c']} | {r['K']} | {r['n']} | {r['S']} | {r['mode']} | {r['kern']} | {r['pf']} | {r['nsps']:.3f} | {r.get('cns', 0):.2f} | {r.get('pns', 0):.2f} | {r.get('cores', 0):.1f} | {wk:.0f} | {r['leaf']:.3f} | {r['prod']:.3f} | "
          f"{s0[3] if s0 else '':} | {s0[5] if s0 else ''} | {('%d: %.0f%%' % busy) if s else ''} |")
