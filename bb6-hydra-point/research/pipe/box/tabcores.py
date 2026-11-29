#!/usr/bin/env python3
# Session 26 (bigbench) -> (1) the table hydra's -WA reads ("pool|team K t ms"), (2) per K the fewest threads that fit
# frac of the window at the target chain rate, pool and napping team, and (3) the predicted free cpus the big RAM
# products need: over the depths K = 2^14 .. 2^KTOP (one depth per power of two, as the run's RAM depths), the mean
# threads held (sum of t x T / window), the peak if every depth's product is in flight at once (sum of t), and the mean
# busy cpus (sum of processor time / window). Times beyond the measured Ks are scaled by K log K (as hydra's -WA does).
#   tabcores.py results/s26-HOST.txt [-o table.txt] [-r 1.05] [-f 0.75] [-k 27] [-u 8.7]
#   (-u: cpus the unpinned workers use besides the products, s25 / rehearsal 3: ~8.7)
import math, re, sys
args = sys.argv[1:]
def opt(name, default):
    if name in args: i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    return default
out = opt("-o", None); rate = float(opt("-r", 1.05)); frac = float(opt("-f", 0.75)); ktop = int(opt("-k", 27)); unp = float(opt("-u", 8.7))
rows = {}   # (kind, K, t) -> (ms, processor ms), q of 1.585 K only
K = None; longq = True
for line in open(args[0], errors="replace"):
    m = re.match(r"K=(\d+) q=(\d+) x (\d+) limbs", line)
    if m:
        K = int(m.group(1)); longq = int(m.group(2)) > 1.2 * K; continue
    if K is None or not longq: continue
    m = re.match(r"\s+one thread:\s+([\d.]+) ms per product.*processor ([\d.]+) ms", line)
    if m: rows[("pool", K, 1)] = (float(m.group(1)), float(m.group(2))); continue
    m = re.match(r"\s+(pool|team)\s+(\d+):\s+([\d.]+) ms per product.*processor\s+([\d.]+) ms", line)
    if m and "MISMATCH" not in line: rows[(m.group(1), K, int(m.group(2)))] = (float(m.group(3)), float(m.group(4)))
if out:
    with open(out, "w") as f:
        for (kind, k, t), (ms, _) in sorted(rows.items()): f.write(f"{kind} {k} {t} {ms:.4f}\n")
def est(kind, k, t, idx):              # idx 0: time, 1: processor; measured K, else K log K from the nearest measured K
    ks = sorted({kk for (kd, kk, tt) in rows if kd == kind and tt == t})
    if not ks: return None
    if k in ks: return rows[(kind, k, t)][idx]
    lo = [x for x in ks if x < k]; hi = [x for x in ks if x > k]
    if lo and hi:
        a, b = lo[-1], hi[0]; va, vb = rows[(kind, a, t)][idx], rows[(kind, b, t)][idx]
        return math.exp(math.log(va) + math.log(k / a) / math.log(b / a) * (math.log(vb) - math.log(va)))
    k0 = lo[-1] if lo else hi[0]; v0 = rows[(kind, k0, t)][idx]
    return v0 * (k * math.log2(k)) / (k0 * math.log2(k0))
def threads(kind): return sorted({t for (kd, kk, t) in rows if kd == kind})
def fit(kind, k):
    w = 64 * k * rate * 1e-6
    for t in threads(kind):
        T = est(kind, k, t, 0)
        if T is not None and T <= frac * w: return t
    return max(threads(kind)) if threads(kind) else None
Ks = sorted({k for (_, k, _) in rows})
print(f"rate {rate} ns/step, fit = the fewest threads with time <= {frac} of the window; q of 1.585 K limbs")
print("| K | window ms | pool 8: ms (of window), processor ms | pool fit: t, ms (of window), processor | team fit: t, ms (of window), processor |")
print("|---|---|---|---|---|")
for k in Ks:
    w = 64 * k * rate * 1e-6
    def cell(kind, t):
        T, P = est(kind, k, t, 0), est(kind, k, t, 1)
        return f"{T:.2f} ({T / w:.2f}), {P:.2f}" if T is not None else "-"
    tp, tt = fit("pool", k), fit("team", k)
    print(f"| {k} | {w:.2f} | {cell('pool', 8)} | {tp}: {cell('pool', tp) if tp else '-'} | {tt}: {cell('team', tt) if tt else '-'} |")
print(f"\npredicted demand of the big RAM products over the depths K = 2^14 .. 2^{ktop} ({ktop - 13} depths), plus {unp} cpus for the unpinned workers:")
def demand(kind, choose):
    held = peak = busy = 0.0; per = []
    for e in range(14, ktop + 1):
        k = 1 << e; w = 64 * k * rate * 1e-6; t = choose(k)
        T, P = est(kind, k, t, 0), est(kind, k, t, 1)
        if T is None: return None
        held += t * min(T, w) / w; peak += t; busy += P / w; per.append(f"2^{e}:{t}")
    return held, peak, busy, per
for name, kind, choose in (("pool, 8 threads everywhere (today)", "pool", lambda k: 8), ("pool, per-depth fit (-WA)", "pool", lambda k: fit("pool", k)),
                           ("napping teams, per-depth fit (-WA -TB)", "team", lambda k: fit("team", k))):
    d = demand(kind, choose)
    if d is None: print(f"- {name}: not measured"); continue
    held, peak, busy, per = d
    print(f"- {name}: mean threads held {held:.1f}, peak {peak:.0f} (all in flight), mean busy cpus {busy:.1f}; "
          f"free cpus needed ~{held + unp:.0f} (mean) to ~{peak + unp:.0f} (peak); threads {' '.join(per)}")
