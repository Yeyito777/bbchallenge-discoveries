#!/usr/bin/env bash
# Session 12 add-on (~4 min): two more B(r,256) budgets on the FLINT-threads lever at 2^34; 2^36 for one that beats
# D (29.85 s at 2^34) by more than 3%. Waits for s12b to finish.
set -u
cd ~/w; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
while ! grep -q "SESSION DONE 12b" $PG; do sleep 2; done
P="-PK 256 -PC 16 -k 256 -TL 256 -PI 1000"
declare -A CFG=( [E]="$P -TF 2 6 -w 4" [F]="$P -TF 2 6 -T 4 -w 2" )   # E: teams of 6 everywhere, 4 FLINT threads; F: D with 2
R=results/s12c-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
for k in E F; do run "E=34 $k" engine-pipe/bin/hydra 34 -t 96 -v ${CFG[$k]}; done
log "s12c 2^34: E $(t_of 'E=34 E') F $(t_of 'E=34 F')"
w=$(for k in E F; do echo "$(t_of "E=34 $k") $k"; done | sort -n | head -1)
if awk -v t="${w% *}" 'BEGIN { exit !(t < 29.849 * 0.97) }'; then k=${w#* }; run "E=36 $k" engine-pipe/bin/hydra 36 -t 96 -v ${CFG[$k]}; log "s12c 2^36: $k $(t_of "E=36 $k")"; fi
log "SESSION DONE 12c"
