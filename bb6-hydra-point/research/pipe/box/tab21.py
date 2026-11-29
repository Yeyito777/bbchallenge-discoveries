#!/usr/bin/env python3
# Session 21's table for DISK's model: per configuration at 2^36 the long-run chain rate (the fixed cost per run from
# C1's 2^34 / 2^36 pair), pinned threads, cpus free of spinners, busy cores, processor by thread kind, peak RSS.
#   tab21.py results/s21-HOST.txt
import re, sys
runs, cur = [], None
for line in open(sys.argv[1], errors="replace"):
    m = re.match(r"== (.+?): cpus (\d+), E=(\d+), (.*)", line)
    if m: cur = {"tag": m.group(1), "cpus": int(m.group(2)), "E": int(m.group(3)), "opts": m.group(4).strip()}; runs.append(cur); continue
    if cur is None: continue
    m = re.search(r"N=(\d+) .*time=([\d.]+) maxrss_mb=([\d.]+)", line)
    if m: cur["N"], cur["wall"], cur["rss"] = int(m.group(1)), float(m.group(2)), float(m.group(3)) / 1024
    m = re.search(r"processor: user ([\d.]+) s, sys ([\d.]+) s, ([\d.]+) cores on average", line)
    if m: cur["cpu"], cur["busy"] = float(m.group(1)) + float(m.group(2)), float(m.group(3))
    m = re.search(r"cores used (\d+)(?:, workers without a core (\d+))?", line)
    if m: cur["pinned"] = int(m.group(1)); cur["nocore"] = int(m.group(2) or 0)
    m = re.search(r"chain pool and disk products on (\d+) cpus free", line)
    if m: cur["free"] = int(m.group(1))
    if line.startswith("processor by thread kind"):
        cur["kind"] = {k: float(v) for k, v in re.findall(r"(\w+) ([\d.]+)", line.split(":", 1)[1])}
    m = re.search(r"pipeline: .* (\d+) stages on (\d+) threads", line)
    if m: cur["stages"], cur["sthreads"] = int(m.group(1)), int(m.group(2))
done = [r for r in runs if "wall" in r]
c34 = next((r for r in done if r["tag"] == "C1 E34"), None); c36 = next((r for r in done if r["tag"] == "C1"), None)
F = 0.0
if c34 and c36:
    rate = (c36["wall"] - c34["wall"]) / (c36["N"] - c34["N"]); F = c36["wall"] - rate * c36["N"]
print(f"fixed cost per run (from C1's 2^34 / 2^36 pair): {F:.1f} s")
print("| config | cpus | 2^36 wall s | long-run ns/step | pinned threads (stage threads) | cpus free of spinners | busy cores | processor s: stages / teams and mid workers / big RAM products (K >= 16,384, FLINT pool) / main / OpenMP pool, power and other | peak RSS GB |")
print("|---|---|---|---|---|---|---|---|---|")
for r in done:
    if r["E"] != 36: continue
    k = r.get("kind", {})
    st = k.get("pstage", 0); tm = k.get("wteam", 0) + k.get("thelp", 0) + k.get("wsmall", 0); big = k.get("wbig", 0) + k.get("flint", 0)
    mn = k.get("main", 0); oth = r.get("cpu", 0) - st - tm - big - mn
    lr = (r["wall"] - F) / r["N"] * 1e9
    print(f"| {r['tag']} | {r['cpus']} | {r['wall']:.1f} | {lr:.3f} | {r.get('pinned', '?')} ({r.get('sthreads', '-')}) | {r.get('free', '?')} | {r.get('busy', 0):.1f} | "
          f"{st:.0f} / {tm:.0f} / {big:.0f} / {mn:.0f} / {oth:.0f} | {r.get('rss', 0):.1f} |")
print("\noptions:"); [print(f"- {r['tag']}: {r['opts']}") for r in done if r["E"] == 36]
