#!/usr/bin/env python3
# Session 25's tables: per arm at 2^36 the long-run chain rate (fixed cost per run from the 2^34 / 2^36 pair of the
# same shape: a for B(r,512), c for B(r,256)), pinned threads, cpus free of spinners, busy cores by thread kind, main's
# waits per K (the sums table's main_wait_s plus the old path's), the K = 256 / 512 team products in situ, peak RSS.
#   tab25.py results/s25-HOST.txt          tab25.py --best results/s25-HOST.txt   (prints a, b or c)
import re, sys
best = sys.argv[1] == "--best"
path = sys.argv[-1]
runs, cur, mode = [], None, None
for line in open(path, errors="replace"):
    m = re.match(r"== (.+?): cpus (\d+), E=(\d+), (.*)", line)
    if m:
        cur = {"tag": m.group(1), "E": int(m.group(3)), "opts": m.group(4).strip(), "wait": {}, "team": {}, "late": []}; runs.append(cur); mode = None; continue
    if cur is None: continue
    m = re.search(r"N=(\d+) .*time=([\d.]+) maxrss_mb=([\d.]+)", line)
    if m: cur["N"], cur["wall"], cur["rss"] = int(m.group(1)), float(m.group(2)), float(m.group(3)) / 1024
    m = re.search(r"processor: user ([\d.]+) s, sys ([\d.]+) s, ([\d.]+) cores on average", line)
    if m: cur["cpu"], cur["busy"] = float(m.group(1)) + float(m.group(2)), float(m.group(3))
    m = re.search(r"cores used (\d+)", line)
    if m: cur["pinned"] = int(m.group(1))
    m = re.search(r"chain pool and disk products on (\d+) cpus free", line)
    if m: cur["free"] = int(m.group(1))
    m = re.search(r"pipeline: .* (\d+) stages on (\d+) threads", line)
    if m: cur["stages"], cur["sthreads"] = int(m.group(1)), int(m.group(2))
    if line.startswith("processor by thread kind"):
        cur["kind"] = {k: float(v) for k, v in re.findall(r"(\w+) ([\d.]+)", line.split(":", 1)[1])}
    m = re.match(r"team d\d+ K=(\d+) size (\d+): (\d+) team products.*?in the team product ([\d.]+) us", line)
    if m: cur["team"][int(m.group(1))] = (int(m.group(2)), float(m.group(4)))
    m = re.search(r"waits for products ([\d.]+) s", line)
    if m: cur["smwait"] = float(m.group(1))
    if line.startswith("sums: workers' waits for inputs by the depth"): mode = "late"; continue
    if mode == "late":
        if re.match(r"^\s*\d+\s+\d+:", line): cur["late"].append(line.strip()); continue
        mode = None
    if line.startswith("depth  Kmax       nodes"): mode = "std"; continue
    if line.startswith("depth  Kmax      jobs"): mode = "sm"; continue
    f = line.split()
    if mode == "std" and f and re.match(r"^[ Pn]", line):
        if f[0] in ("P", "n"): f = f[1:]
        if len(f) >= 7 and f[0].isdigit():
            k = int(f[1]); cur["wait"][k] = cur["wait"].get(k, 0) + float(f[6])
        else: mode = None
    elif mode == "sm" and f and f[0].isdigit() and len(f) >= 17:
        k = int(f[1]); w = re.match(r"([\d.]+)\(", f[16])
        if w: cur["wait"][k] = cur["wait"].get(k, 0) + float(w.group(1))
    elif mode == "sm": mode = None
done = [r for r in runs if "wall" in r]
def fixed(shape):
    p34 = next((r for r in done if r["tag"] == shape + " E34"), None); p36 = next((r for r in done if r["tag"] == shape), None)
    if not (p34 and p36): return None
    rate = (p36["wall"] - p34["wall"]) / (p36["N"] - p34["N"]); return p36["wall"] - rate * p36["N"]
Fa, Fc = fixed("a"), fixed("c")
if Fa is None: Fa = 7.7
if Fc is None: Fc = Fa
def F_of(r): return Fc if re.match(r"c\b|c again|[dg] \(c", r["tag"]) else Fa
def lr(r): return (r["wall"] - F_of(r)) / r["N"] * 1e9
if sys.argv[1] in ("--tk", "--tkw"):        # arm f's team cap from a's waits at K = 4,096 and 8,192
    a = next((r for r in done if r["tag"] == "a"), None); w = a["wait"] if a else {}
    w4, w8 = w.get(4096, 0.0), w.get(8192, 0.0)
    print(f"K 4096 {w4:.2f} s, K 8192 {w8:.2f} s" if sys.argv[1] == "--tkw" else ("8192" if w4 > w8 else "none")); sys.exit(0)
if sys.argv[1] == "--bestall":              # arm g: the best 2^36 arm so far (not e, the -WS control; not g)
    cand = [(lr(r), r["tag"]) for r in done if r["E"] == 36 and r["tag"] != "e" and not r["tag"].startswith("g")]
    print(min(cand)[1] if cand else "a"); sys.exit(0)
if best:
    cand = [(lr(r), r["tag"]) for r in done if r["E"] == 36 and r["tag"] in ("a", "b", "c")]
    print(min(cand)[1] if cand else "a"); sys.exit(0)
print(f"fixed cost per run: B(r,512) {Fa:.1f} s, B(r,256) {Fc:.1f} s (from each shape's 2^34 / 2^36 pair)\n")
print("| arm | 2^36 wall s | long-run ns/step | pinned (stage threads) | cpus free of spinners | busy cores: all = stages + teams and mid workers + big RAM products + main + other | main's waits s: K 256 / 512 / 1024 / 2048-8192 / 16384-2^20 / above | team product in situ us: K 256 / 512 (team) | peak RSS GB |")
print("|---|---|---|---|---|---|---|---|---|")
def band(w, lo, hi): return sum(v for k, v in w.items() if lo <= k <= hi)
for r in done:
    if r["E"] != 36: continue
    k = r.get("kind", {}); wall = r["wall"]
    st = k.get("pstage", 0); tm = k.get("wteam", 0) + k.get("thelp", 0) + k.get("wsmall", 0); big = k.get("wbig", 0) + k.get("flint", 0)
    mn = k.get("main", 0); oth = r.get("cpu", 0) - st - tm - big - mn
    w = r["wait"]
    waits = " / ".join(f"{x:.1f}" for x in (band(w, 256, 256), band(w, 512, 512), band(w, 1024, 1024), band(w, 2048, 8192), band(w, 16384, 1 << 20), band(w, (1 << 20) + 1, 1 << 40)))
    t = r["team"]; tp = " / ".join(f"{t[K][1]:.1f} ({t[K][0]})" if K in t else "-" for K in (256, 512))
    print(f"| {r['tag']} | {wall:.1f} | {lr(r):.3f} | {r.get('pinned', '?')} ({r.get('sthreads', '-')}) | {r.get('free', '?')} | "
          f"{r.get('busy', 0):.1f} = {st / wall:.1f} + {tm / wall:.1f} + {big / wall:.1f} + {mn / wall:.1f} + {oth / wall:.1f} | {waits} | {tp} | {r.get('rss', 0):.1f} |")
print("\nmain's waits per K (s), every K with a wait of at least 0.05 s:")
for r in done:
    if r["E"] != 36: continue
    print(f"- {r['tag']}: " + ", ".join(f"{K}: {v:.2f}" for K, v in sorted(r["wait"].items()) if v >= 0.05) + (f"; sums 'waits for products' {r['smwait']:.1f} s" if "smwait" in r else ""))
print("\nworkers' waits for late inputs (sums 6262eca; depth K: from depth(K) count seconds), K 1,024-65,536:")
for r in done:
    if r["E"] != 36 or not r["late"]: continue
    keep = [l for l in r["late"] if 1024 <= int(l.split()[1].rstrip(":")) <= 65536]
    print(f"- {r['tag']}: " + " | ".join(keep))
print("\noptions:")
for r in done: print(f"- {r['tag']} (2^{r['E']}, {r['wall']:.1f} s): {r['opts']}")
