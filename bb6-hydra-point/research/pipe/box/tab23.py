#!/usr/bin/env python3
# Session 23 tables: teambench (us per product by mode, and the phases as the leader sees them: set-up + own share +
# wait) and the engine's team lines.   tab23.py results/s23/s23-HOST.txt
import re, sys

txt = open(sys.argv[1]).read()
runs = re.split(r'^== ', txt, flags=re.M)[1:]
num = r'([0-9.]+)'
print('| run | mode | worker product | residues | transforms | CRT | overhang | hand-over | longest | team preempted | mismatch |')
print('|---|---|---|---|---|---|---|---|---|---|---|')
for r in runs:
    head = r.splitlines()[0]
    if not head.startswith('teambench'):
        continue
    a = head.split()
    K, q, np_, t, cpus, flat = a[1], a[2], a[3], a[4], a[6], a[7]
    env = ''.join(' ' + w for w in a[8:])
    spread = ' spread' if cpus.startswith('0,8,') else ''
    info = re.search(r'np (\d+), (\d+) bits', r)
    tag = f'K={K} q={q} np{info.group(1) if info else np_} t{t} {"flat" if flat == "1" else "hub"}{spread}{env}'
    for m in re.finditer(r'^(iso|in|out|both) +worker product ' + num + r' us .*?\n((?:     .*\n){4})', r, flags=re.M):
        mode, wp, body = m.group(1), m.group(2), m.group(3)
        ph = []
        for name in ('residues', 'transforms', 'CRT'):
            pm = re.search(name + r' +set-up ' + num + r' +leader share ' + num + r' +leader waits ' + num, body)
            ph.append(sum(float(x) for x in pm.groups()) if pm else float('nan'))
        line = r[m.start():m.end()]
        ov = re.search(r'overhang ' + num, line).group(1)
        ho = re.search(r'hand-over ' + num, line).group(1)
        lg = re.search(r'longest ' + num + ' us', line)
        bad = 'MISMATCH' in line.splitlines()[0]
        pre = re.search(r'team preempted (\d+)', line)
        print(f'| {tag} | {mode} | {wp} | {ph[0]:.2f} | {ph[1]:.2f} | {ph[2]:.2f} | {ov} | {ho} | {lg.group(1) if lg else ""} | {pre.group(1) if pre else ""} | {"YES" if bad else ""} |')
print()
for r in runs:
    head = r.splitlines()[0]
    if head.startswith('teambench'):
        continue
    t = re.search(r'time=' + num, r)
    print(f'### {head}\n- time {t.group(1) if t else "?"} s; ' + '; '.join(l.strip() for l in r.splitlines() if l.startswith('wall ') or l.startswith('processor:')))
    for l in r.splitlines():
        if l.startswith('team d') or l.lstrip().startswith(('residues', 'transforms', 'CRT', 'longest')) or l.startswith('context switches'):
            print('    ' + l.strip())
    print()
