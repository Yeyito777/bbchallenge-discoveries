#!/usr/bin/env bash
# Session 14 add-on (~5 min, after s14): stage 1 on the main thread's SMT sibling (-PH2, engine 547e7de), at 2^34
# with and without -PX, 2^36 for the better; then the standalone pipeline with per-stage accounting (B(r,256), 26
# stages, 10 s each) one stage per core, stage 1 on main's sibling, and stages on pairs from stage 1.
set -u
cd ~/w; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
while ! grep -q "^.* SESSION DONE$" $PG; do sleep 3; done
(cd engine-pipe && make -j64 bin/hydra > ../results/build14b.log 2>&1) || { log "s14b build failed"; exit 1; }
(cd pipe && make bin/pipebench_stats > ../results/build14b-pipe.log 2>&1) || log "s14b pipebench build failed"
B5="-PK 512 -PC 16 -PI 1000 -TF 1 8 -w 4"
R=results/s14b-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
run "E=34 PH2 PX" engine-pipe/bin/hydra 34 -t 192 -v $B5 -PH2 -PX
run "E=34 PH2" engine-pipe/bin/hydra 34 -t 192 -v $B5 -PH2
w=$(for k in "PH2 PX" "PH2"; do echo "$(t_of "E=34 $k")|$k"; done | sort -n | head -1 | cut -d'|' -f2)
if [ "$w" = "PH2 PX" ]; then o="-PH2 -PX"; else o="-PH2"; fi
run "E=36 $w" engine-pipe/bin/hydra 36 -t 192 -v $B5 $o
log "s14b: 2^34 PH2 PX $(t_of 'E=34 PH2 PX') PH2 $(t_of 'E=34 PH2') 2^36 $w $(t_of "E=36 $w")"
L1=$(seq -s, 0 25); L2=$(for i in $(seq 0 12); do echo -n "$i,$((i + 96)),"; done | sed 's/,$//'); L3="0,$(for i in $(seq 1 13); do echo -n "$i,$((i + 96)),"; done | cut -d, -f1-25)"
for L in "$L1" "$L2" "$L3"; do echo "== pipebench cpus $L" >> $R; pipe/bin/pipebench_stats -S 26 -c 16 -K 256 -secs 10 -cpus "$L" >> $R 2>&1; done
log "s14b pipebench: $(grep -o '[0-9.]* us/block; leaf [0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE 14b"
