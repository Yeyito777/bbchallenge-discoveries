#!/usr/bin/env bash
# Session 7: M3 measured (coarse): the engine at 2^32 and 2^34, THP always, per-depth profile and processor time.
#   nohup bash pipe/box/s7.sh > results/s7.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
R=results/s7-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
for P in "" "-M3 1" "-M3 2" "-M3 3" "-PK 256 -PC 16" "-PK 256 -PC 16 -M3 3"; do run "E=32 $P" engine-pipe/bin/hydra 32 -t $NC -v $P; done
log "2^32: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
for P in "" "-M3 3" "-PK 256 -PC 16" "-PK 256 -PC 16 -M3 3"; do run "E=34 $P" engine-pipe/bin/hydra 34 -t $NC -v $P; done
best=$(awk '/^== E=34/{c=$0; sub(/^== E=34 ?/, "", c); sub(/:.*/, "", c)} /^N=17179869184/{split($0, a, "time="); split(a[2], b, " "); print b[1] "|" c}' $R | sort -n | head -1 | cut -d'|' -f2)
run "E=34 repeat $best" engine-pipe/bin/hydra 34 -t $NC -v $best
log "2^34: $(grep -A400 'E=34' $R | grep -o 'time=[0-9.]*' | tr '\n' ' ')"
log "SESSION DONE"
