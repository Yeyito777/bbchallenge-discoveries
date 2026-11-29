#!/usr/bin/env python3
# Tables for session 13 (thread scaling): per run wall, processor time, peak RSS and the per-step figures; and the
# per-depth cost at one thread.   tab13.py results/s13-TAG.txt
import re, sys

runs, cur = [], None
for line in open(sys.argv[1], errors="replace"):
    m = re.match(r"== (.+?): C=(\d+) E=(\d+) ", line)
    if m:
        cur = {"tag": m.group(1), "C": int(m.group(2)), "E": int(m.group(3)), "depth": []}
        runs.append(cur); continue
    if cur is None: continue
    m = re.match(r"processor: user ([\d.]+) s, sys ([\d.]+) s, ([\d.]+) cores on average", line)
    if m: cur["user"], cur["sys"], cur["avg"] = map(float, m.groups()); continue
    m = re.match(r"N=(\d+) .*time=([\d.]+) maxrss_mb=([\d.]+)", line)
    if m: cur["N"], cur["wall"], cur["rss"] = int(m.group(1)), float(m.group(2)), float(m.group(3)) / 1024; continue
    f = line.split()
    if len(f) >= 9 and (f[0] in "Pn" and f[1].isdigit() or f[0].isdigit()):
        o = 1 if f[0] in ("P", "n") else 0
        try: cur["depth"].append((int(f[o]), int(f[o + 1]), int(f[o + 2]), float(f[o + 3]), float(f[o + 4]), float(f[o + 5]), float(f[o + 6])))
        except ValueError: pass

print("| run | C | 2^E | wall s | ns/step (wall) | user+sys s | core-ns/step (processor) | C x wall ns/step | busy cores | peak RSS GB |")
print("|---|---|---|---|---|---|---|---|---|---|")
for r in runs:
    if "wall" not in r: continue
    N, cpu = r["N"], r.get("user", 0) + r.get("sys", 0)
    print(f"| {r['tag']} | {r['C']} | {r['E']} | {r['wall']:.2f} | {r['wall'] / N * 1e9:.2f} | {cpu:.0f} | {cpu / N * 1e9:.2f} | "
          f"{r['C'] * r['wall'] / N * 1e9:.2f} | {r.get('avg', 0):.1f} | {r['rss']:.1f} |")

for r in runs:
    if r["C"] != 1 or "wall" not in r: continue
    N = r["N"]
    print(f"\nper depth, {r['tag']} (one thread, no workers): ns/step = (inline products + adds) / N")
    print("| depth | K limbs | nodes | products s | adds s | ns/step |")
    print("|---|---|---|---|---|---|")
    tot = 0.0
    for d, K, n, mul, add, wm, mw in r["depth"]:
        if n == 0 or (mul + add) == 0: continue
        tot += mul + add
        print(f"| {d} | {K} | {n} | {mul:.2f} | {add:.2f} | {(mul + add) / N * 1e9:.3f} |")
    print(f"| rest (leaves K <= 16, untimed small depths, setup) | | | | | {(r['wall'] - tot) / N * 1e9:.3f} |")
