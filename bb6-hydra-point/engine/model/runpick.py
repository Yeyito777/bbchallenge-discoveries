#!/usr/bin/env python3
"""Pick the best run from chain configurations x disk configurations (DISK lane, model/disk.py underneath).

  runpick.py [chain=NAME:NS_PER_STEP:FREE_CPUS:RAM_CORE_NS_PER_STEP ...] [disk=NAME:CORE_S_PER_GB:GBPS_PER_PRODUCT:MAIN_NS:IO[:AGG] ...]
             [threads=24] [N=114817814715809] [ooc_max=9]

  chain: the chain's own rate (ns/step, RAM part, from PIPE's table), the cpus free of spinning threads, and the
         RAM products' processor time per step. Cores for the disk products = FREE - RAM / (chain ns/step).
  disk:  the disk products' processor time per GB of output (cached transform; x1.4 without), one product's output
         rate at `threads` threads, the main thread's disk-depth work (ns/step, added to the chain), and the drive
         bytes factor, and the drives' aggregate share of their read/write limits (default 0.48 [M session 5]). Defaults: a (integration before session 9), b (pool + -DSUM), c (+ per-drive queues at
         24 core-s/GB, speed kept) [M session 9 on 16 drives, 24 threads per product].
Prints every combination's run (days), the chain alone, waits, what binds, and the best per disk configuration."""
import subprocess, re, sys, os
E = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'disk.py')
N24 = "2:83,3:66,4:40,5:30,6:17,7:14,8:14,9:13,10:13,11:13"
DISK = {'a': (42, 0.30, 0.15, 1.0), 'b': (36, 0.37, 0.03, 1.035), 'c': (24, 0.37, 0.03, 1.035)}
CHAIN = {'today': (1.27, 91, 45)}
opt = dict(threads=24, N=114817814715809, ooc_max=9)
chains, disks = {}, {}
for a in sys.argv[1:]:
    k, v = a.split('=', 1)
    if k == 'chain': n, *x = v.split(':'); chains[n] = tuple(float(y) for y in x)
    elif k == 'disk': n, *x = v.split(':'); disks[n] = tuple(float(y) for y in x)
    else: opt[k] = float(v)
chains = chains or CHAIN; disks = disks or DISK
def run(ch, dk):
    ns, free, ram = ch; cpu, rate, extra, io = dk[:4]; agg = dk[4] if len(dk) > 4 else 0.48
    sig = ns + extra; cores = max(4.0, free - ram / sig)
    eff = rate * cpu / opt['threads']
    o = subprocess.run(['python3', E, 'drives=16', f'agg_eff={agg / io:.4f}', 'drive_eff=0.55', 'eff3=0.30', f'cpu_bhat={cpu}', f'cpu_plain={cpu * 1.4}',
                        f'cpu_eff={eff:.4f}', f'cores={cores:.1f}', f'threads={opt["threads"]:.0f}', 'buf_gb=2.1', 'engine_gb=0', 'bhat_from=3', 'store_tb=40',
                        f'sigma={sig}', f'ram_need={N24}', f'N={int(opt["N"])}', f'ooc_max={int(opt["ooc_max"])}'], capture_output=True, text=True).stdout
    g = lambda pat: re.search(pat, o).group(1)
    lim = {}
    for q in re.findall(r'quarter \d of the chain: products in flight ([0-9.]+) h of [0-9.]+ h; limit: (.*)', o):
        for part in q[1].split(', '):
            w, pc = part.rsplit(' ', 1); lim[w] = lim.get(w, 0) + float(q[0]) * float(pc[:-1]) / 100
    tl = sum(lim.values()) or 1
    fl = re.search(r'products in flight \(share of the time any are\): (.*); cores kept busy by the products ([0-9.]+)', o)
    return dict(run=float(g(r'-> run ([0-9.]+) days')), chain=float(g(r'ns/step: ([0-9.]+) days')), waits=float(g(r'waits ([0-9.]+) h')), cores=cores,
                lim=', '.join(f"{k} {100 * v / tl:.0f}%" for k, v in sorted(lim.items(), key=lambda x: -x[1])), fl=fl.group(1) if fl else '', busy=float(fl.group(2)) if fl else 0)
best = {}
for dn, dk in disks.items():
    for cn, ch in chains.items():
        r = run(ch, dk)
        print(f"disk {dn} x chain {cn} ({ch[0]} ns/step, {ch[1]:.0f} free cpus, RAM {ch[2]} core-ns/step): run {r['run']:.2f} d (chain {r['chain']:.2f} d, waits {r['waits']:.1f} h); "
              f"{r['cores']:.0f} cores for disk products, {r['busy']:.0f} busy; limits while products run: {r['lim']}")
        if dn not in best or r['run'] < best[dn][1]: best[dn] = (cn, r['run'])
for dn, (cn, d) in best.items(): print(f"best for disk {dn}: chain {cn}, {d:.2f} days")
