#!/usr/bin/env bash
# confined_bc.sh (lane PIPE, for DISK's box): arms b and c of session 25 at 2^36, each confined to cpus 0-139 (the
# chain side beside a 52-cpu disk set), with main's waits per K for each, then the option line to rehearse. If c is
# within 2% of b, c wins: its 21 fewer pinned threads leave more cpus for the disk side. ~3.5 min of runs.
#   b  B(r,512), 51 stages, team 6 at K = 512 (79 pinned on 192 cpus)
#   c  B(r,256), 26 stages, teams of 6 at K = 256 and 512 (60 pinned)
# Assumptions:
#   - run from the directory that holds the engine tree, as in s25 (~/w): $E (default engine-next2) with bin/hydra
#     built from next2 e0ed91d or later (-SM -SMF -TQ -TC -WS), and pipe/box/tab25.py next to it;
#   - a 192-cpu box with nothing else running: cpus 140-191 must stay idle (a disk test there skews the comparison);
#   - RAM only (no -D): -DC applies only with disk depths, so the confinement is taskset 0-139 with -t 140, as s25's g;
#   - the two walls are compared as measured (their fixed costs differ by ~0.8 s, 1%, in c's favour: s25 7.0 / 6.2 s).
#   bash pipe/box/confined_bc.sh                 env E=engine dir, NCPU=140, REPORT_ONLY=results file (parse only)
set -u
E=${E:-engine-next2}; NC=${NCPU:-140}; H=$(hostname 2>/dev/null || cat /proc/sys/kernel/hostname)
B="-PK 512 -PC 16 -TF 1 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1"
C="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1"
if [ -n "${REPORT_ONLY:-}" ]; then R=$REPORT_ONLY; else
  [ -x "$E/bin/hydra" ] || { echo "confined_bc: no $E/bin/hydra (build next2 first)"; exit 1; }
  [ -f pipe/box/tab25.py ] || { echo "confined_bc: no pipe/box/tab25.py here"; exit 1; }
  mkdir -p results; R=results/confined_bc-$H.txt; : > "$R"
  for arm in b c; do
    if [ $arm = b ]; then O=$B; else O=$C; fi
    echo "== $arm: cpus $NC, E=36, $O" >> "$R"
    /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" taskset -c 0-$((NC - 1)) "$E/bin/hydra" 36 -t $NC -v $O 2>&1 | grep -vE "^ *$" >> "$R"
    echo "$(date -u +%H:%M:%S) $arm done" >&2
  done
fi
field() { awk -v t="== $1:" -v k="$2" 'index($0, t) == 1 {f = 1; next} /^== / {f = 0} f && /^N=/ {split($0, a, k "="); split(a[2], b, " "); print b[1]; exit}' "$R"; }
WB=$(field b time); WC=$(field c time); MB=$(field b mod4); MC=$(field c mod4)
echo "b (B(r,512), team 6): ${WB:-FAILED} s; c (B(r,256), teams of 6): ${WC:-FAILED} s   [2^36 on cpus 0-$((NC - 1)); results in $R]"
[ -n "$MB" ] && [ -n "$MC" ] && [ "$MB" != "$MC" ] && echo "WARNING: b and c disagree on H^N mod 4 ($MB / $MC)"
python3 -I pipe/box/tab25.py "$R" | sed -n "/main's waits per K/,/^\$/p"
if [ -z "$WB" ] && [ -z "$WC" ]; then echo "REHEARSE: none (both runs failed; see $R)"; exit 1; fi
WIN=$(awk -v b="$WB" -v c="$WC" 'BEGIN { if (b == "") print "c"; else if (c == "") print "b"; else print (c <= 1.02 * b) ? "c" : "b" }')
echo "winner: $WIN (c wins when its wall is within 2% of b's)"
if [ "$WIN" = c ]; then echo "REHEARSE: $C"; else echo "REHEARSE: $B"; fi
