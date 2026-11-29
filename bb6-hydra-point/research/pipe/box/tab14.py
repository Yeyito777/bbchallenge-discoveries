#!/usr/bin/env python3
# "What binds" breakdown of engine -v runs (one block per "== tag:" header): wall, processor, the pipeline (node time,
# stage 0's leaf / other / waiting per block), main's adds, main's waits per K, stage threads.  tab14.py FILE...
import re, sys

def parse(path):
    runs, cur = [], None
    for line in open(path, errors="replace"):
        m = re.match(r"== (.+?): ", line)
        if m:
            cur = {"tag": m.group(1), "depth": []}; runs.append(cur); continue
        if cur is None: continue
        m = re.match(r"processor: user ([\d.]+) s, sys ([\d.]+) s, ([\d.]+) cores on average", line)
        if m: cur["cpu"] = float(m.group(1)) + float(m.group(2)); cur["avg"] = float(m.group(3)); continue
        m = re.match(r"N=(\d+) .*time=([\d.]+) maxrss_mb=([\d.]+)", line)
        if m: cur["N"], cur["wall"], cur["rss"] = int(m.group(1)), float(m.group(2)), float(m.group(3)) / 1024; continue
        m = re.match(r"pipeline: (\d+) stages; stage threads 1..\d+ working ([\d.]+) s, spinning in nodes ([\d.]+) s, "
                     r"spinning between nodes ([\d.]+) s, napping ([\d.]+) s; stage 0 \(main\) in nodes ([\d.]+) s, of it leaf ([\d.]+) s, waiting ([\d.]+)", line)
        if m: cur["pipe"] = [float(x) for x in m.groups()]; continue
        m = re.match(r"cpus \d+, cores \d+, .*cores used (\d+)", line)
        if m: cur["pinned"] = int(m.group(1)); continue
        f = line.split()
        if len(f) >= 9 and ((f[0] in ("P", "n") and f[1].isdigit()) or f[0].isdigit()):
            o = 1 if f[0] in ("P", "n") else 0
            try: cur["depth"].append([float(x) for x in f[o:o + 9]])
            except ValueError: pass
    return [r for r in runs if "wall" in r]

for path in sys.argv[1:]:
    for r in parse(path):
        N, wall = r["N"], r["wall"]; ns = lambda s: s / N * 1e9
        adds = sum(d[4] for d in r["depth"]); waits = {int(d[1]): d[6] for d in r["depth"] if d[6] > 0.05}
        pn = sum(d[7] for d in r["depth"]); ps = sum(d[8] for d in r["depth"])
        line = f"{r['tag']}: wall {wall:.2f} s = {ns(wall):.3f} ns/step; processor {r.get('cpu', 0):.0f} s ({r.get('avg', 0):.1f} cores avg), pinned {r.get('pinned', '?')}, peak RSS {r['rss']:.1f} GB"
        print(line)
        if pn:
            blocks = N / 1024
            S, work, spin_in, spin_btw, nap, s0, leaf, wt = r["pipe"]
            print(f"   pipeline {ps:.1f} s = {ns(ps):.3f} ns/step ({ps / pn * 1e6:.2f} us/node); stage 0 per block: in nodes {s0 / blocks * 1e6:.3f} us, "
                  f"leaf {leaf / blocks * 1e6:.3f}, other {(s0 - leaf - wt) / blocks * 1e6:.3f}, waiting {wt / blocks * 1e6:.3f}; "
                  f"stages 1..: working {work / wall:.1f} cores, spinning {(spin_in + spin_btw) / wall:.1f} cores")
        w = ", ".join(f"K={k}: {v:.1f}" for k, v in sorted(waits.items()))
        print(f"   main's adds {adds:.1f} s = {ns(adds):.3f} ns/step; main's waits {sum(waits.values()):.1f} s = {ns(sum(waits.values())):.3f} ns/step ({w})")
        rest = wall - ps - adds - sum(waits.values())
        print(f"   rest (leaves outside the pipeline, setup, untimed) {rest:.1f} s = {ns(rest):.3f} ns/step")
