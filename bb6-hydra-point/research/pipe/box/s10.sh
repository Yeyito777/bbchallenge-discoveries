#!/usr/bin/env bash
# Session 10 (proposed, dev box c8g.12xlarge, ~13 min with the bootstrap): does M3 step 4/5 with no-nap workers stop
# losing on 48 cores? test.sh twice, then 2^34 with the per-depth profile.
#   nohup bash pipe/box/s10.sh > results/s10.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j16 bin/hydra bin/hydra_ref > ../results/build10.log 2>&1) || { log "s10 build failed"; exit 1; }
T=results/s10test-$H.txt; : > $T
for P in "-M3 5 -M3K 4096 -M3S 1" "-PK 256 -PC 16 -M3 4 -M3K 4096 -M3S 1 -Z 2"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> $T
done
log "s10 test.sh: $(grep -c ' 0 failures' $T) of 2 at 0 failures"
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
R=results/s10-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
for P in "" "-M3 5 -M3K 4096 -M3S 1" "-M3 4 -M3K 4096 -M3S 1" "-M3 5 -M3K 4096" "-M3 2 -M3K 4096 -M3S 1"; do run "E=34 $P" engine-pipe/bin/hydra 34 -t $NC -v $P; done
log "s10 2^34: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
