#!/usr/bin/env bash
# Session 11 (proposed, dev box c8g.12xlarge, ~13 min with the bootstrap): M3 with the yield loops gone (1bdb157):
# step 4 (the one that can take the adds off the chain) at 2^34, against M3 off and step 5. test.sh twice.
#   nohup bash pipe/box/s11.sh > results/s11.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j16 bin/hydra bin/hydra_ref > ../results/build11.log 2>&1) || { log "s11 build failed"; exit 1; }
(cd pipe && mkdir -p bin && gcc -O2 -std=gnu11 -I../engine-pipe/fftp -o bin/m3addtest m3addtest.c -lgmp -lpthread) || { log "s11 m3addtest build failed"; exit 1; }
T=results/s11test-$H.txt; : > $T
for P in "-M3 4 -M3K 4096" "-PK 256 -PC 16 -M3 4 -M3K 4096 -M3S 1 -Z 2"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> $T
done
log "s11 test.sh: $(grep -c ' 0 failures' $T) of 2 at 0 failures"
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
R=results/s11-$H.txt; : > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
for P in "" "-M3 4 -M3K 4096" "-M3 4 -M3K 4096 -M3S 1" "-M3 5 -M3K 4096" "-M3 4 -M3K 16384"; do run "E=34 $P" engine-pipe/bin/hydra 34 -t $NC -v $P; done
pipe/bin/m3addtest 2000 12 > results/s11m3add-$H.txt 2>&1 || true
log "s11 m3addtest: $(cat results/s11m3add-$H.txt)"
log "s11 2^34: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
