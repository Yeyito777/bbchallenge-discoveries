#!/usr/bin/env bash
# Session 8 (same box as 6-7, ~6 min): M3 only at the large depths (-M3K), at 2^34 with the per-depth profile.
#   nohup bash pipe/box/s8.sh > results/s8.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j16 bin/hydra bin/hydra_ref > ../results/build8.log 2>&1) || { log "s8 build failed"; exit 1; }
T=results/s8test-$H.txt; : > $T
for P in "-M3 3 -M3K 2048" "-PK 256 -PC 16 -M3 3 -M3K 4096" "-M3 2 -M3K 8192 -Z 2"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> $T
done
log "s8 test.sh: $(grep -c ' 0 failures' $T) of 3 at 0 failures"
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
R=results/s8-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
for P in "-M3 3 -M3K 4096" "-M3 3 -M3K 32768" "-M3 2 -M3K 4096" "-PK 256 -PC 16 -M3 3 -M3K 4096"; do run "E=34 $P" engine-pipe/bin/hydra 34 -t $NC -v $P; done
log "s8 2^34: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
