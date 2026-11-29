#!/usr/bin/env bash
# Session 4 (48-core Graviton4 dev box, ~10 min): the leaf's multiply loop, the split first-child product, -A.
#   nohup bash pipe/box/s4.sh > results/s4.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
log "start, $NC cores, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"
(cd pipe && make -j16 bin/pipetest bin/pipetest_stress bin/pipebench leafvar bin/prodbench > ../results/build-pipe.log 2>&1) || { log "pipe build failed"; tail -5 results/build-pipe.log >> $PG; exit 1; }
(cd engine-pipe && make -j16 bin/hydra > ../results/build-engine-pipe.log 2>&1) || { log "engine build failed"; exit 1; }
log built
T=results/s4tests-$H.txt
( cd pipe
  for v in "" _lm1 _lm2; do ./bin/pipetest$v -S 26 -c 16 -K 256 -m 0 -n 400 -p 40 -cpu 0; ./bin/pipetest$v -S 26 -c 8 -K 128 -m 0 -n 200 -p 0 -cpu 0; done
  ./bin/pipetest_stress -S 44 -c 16 -K 448 -m 0 -n 100 -p 10 -cpu 0
) > $T 2>&1
log "tests: $(grep -c ' 0 failures' $T) of 7 at 0 failures"
B=results/s4bench-$H.txt
( cd pipe
  for v in "" _lm1 _lm2; do echo "== leaf variant ${v:-_lm0}"; ./bin/pipebench$v -S 26 -c 16 -K 256 -m 0 -secs 10 -cpu 0; done
) > $B 2>&1
log "bench: $(grep -o 'ns/step' $B | wc -l) runs"
pipe/bin/prodbench 0.2 12 512:256 512:300 512:406 split:512:512:4 split:512:512:5 split:512:512:6 split:512:812:5 split:512:812:6 > results/s4prod-$H.txt 2>&1
log "prodbench done"
R=results/s4eng-$H.txt
for P in "" "-A 131072" "-A 262144" "-PK 256 -PC 16 -k 256 -TL 256"; do
  echo "== E=33 $P"; engine-pipe/bin/hydra 33 -t $NC -v $P 2>&1 | grep -vE "^ *$"
done > $R 2>&1
log "engine done: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
