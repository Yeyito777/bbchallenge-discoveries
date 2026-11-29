import subprocess, re, sys
E = '/home/yeyito/Workspace/research/bbchallenge-discoveries/release/part1/repo/bb6-hydra-point/research/engine-int/model/disk.py'
N24 = "2:83,3:66,4:40,5:30,6:17,7:14,8:14,9:13"
# config: (label, cpu core-s/GB with a cached transform, per-product output GB/s at 24 threads, chain extra ns/step for the main thread's disk work, drive bytes factor)
CF = [('a today', 42, 0.30, 0.15, 1.0), ('b pool + sums', 36, 0.37, 0.03, 1.035), ('c + queues, speed kept', 24, 0.37, 0.03, 1.035)]
if len(sys.argv) > 2: CF = [('b, 48 thr/product (rate x2 if thread-bound)', 36, 0.74, 0.03, 1.035), ('c, 48 thr/product', 24, 0.74, 0.03, 1.035)]
def run(cpu, rate, extra, io, sram, ramns, agg=0.48):
    sig = sram + extra; cores = max(4, 91 - ramns / sig)
    eff = rate * cpu / 24   # 24 threads: the measured rate
    o = subprocess.run(['python3', E, 'drives=16', f'agg_eff={agg * (1 / io):.4f}', 'drive_eff=0.55', 'eff3=0.30', f'cpu_bhat={cpu}', f'cpu_plain={cpu * 1.4}',
                        f'cpu_eff={eff:.4f}', f'cores={cores:.1f}', 'threads=24', 'buf_gb=2.1', 'engine_gb=0', 'bhat_from=3', 'store_tb=40', f'sigma={sig}', f'ram_need={N24}'],
                       capture_output=True, text=True).stdout
    run_d = float(re.search(r'-> run ([0-9.]+) days', o).group(1)); chain_d = float(re.search(r'ns/step: ([0-9.]+) days', o).group(1))
    busy = float(re.search(r'drive-busy ([0-9.]+) days', o).group(1)); waits = float(re.search(r'waits ([0-9.]+) h', o).group(1))
    q = re.findall(r'quarter (\d) of the chain: products in flight ([0-9.]+) h of ([0-9.]+) h; limit: (.*)', o)
    fl = re.search(r'products in flight \(share of the time any are\): (.*); cores kept busy by the products ([0-9.]+) on average while any run, ([0-9]+) core-h', o)
    return dict(run=run_d, chain=chain_d, busy=busy, waits=waits, cores=cores, q=q, fl=fl.group(1) if fl else '', cb=float(fl.group(2)) if fl else 0, ch=int(fl.group(3)) if fl else 0)
mode = sys.argv[1] if len(sys.argv) > 1 else 'main'
if mode == 'main':
    for lab, cpu, rate, extra, io in CF:
        for ramns in (41, 50):
            r = run(cpu, rate, extra, io, 1.27, ramns)
            print(f"{lab}, RAM products {ramns} core-ns/step: chain {r['chain']:.2f} d, run {r['run']:.2f} d (waits {r['waits']:.1f} h), drive-busy {r['busy']:.2f} d, cores for disk products {r['cores']:.0f}, busy {r['cb']:.0f} on average, {r['ch']} core-h")
            for qq in r['q']: print(f"    quarter {qq[0]}: products {qq[1]} of {qq[2]} h; {qq[3]}")
            print(f"    products in flight: {r['fl']}")
else:
    for lab, cpu, rate, extra, io in CF:
        row = []
        for s in (1.27, 1.1, 1.0, 0.9, 0.75, 0.6):
            r = run(cpu, rate, extra, io, s, 45); row.append(f"{s}: {r['run']:.2f} d (chain {r['chain']:.2f}, {r['cores']:.0f} cores)")
        print(lab + ' | ' + ' | '.join(row))
