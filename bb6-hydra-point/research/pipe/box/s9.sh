#!/usr/bin/env bash
# Session 9 (same box as 6-8, ~5 min): M3 step 4 (main adds the low block itself) at 2^34, with the per-depth profile.
#   nohup bash pipe/box/s9.sh > results/s9.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j16 bin/hydra bin/hydra_ref > ../results/build9.log 2>&1) || { log "s9 build failed"; exit 1; }
T=results/s9test-$H.txt; : > $T
for P in "-M3 4" "-PK 256 -PC 16 -M3 4 -M3K 2048 -Z 2"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> $T
done
log "s9 test.sh: $(grep -c ' 0 failures' $T) of 2 at 0 failures"
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
R=results/s9-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
for P in "-M3 4" "-M3 4 -M3K 4096" "-PK 256 -PC 16 -M3 4 -M3K 4096"; do run "E=34 $P" engine-pipe/bin/hydra 34 -t $NC -v $P; done
log "s9 2^34: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
