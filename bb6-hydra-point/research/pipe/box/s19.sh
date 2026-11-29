#!/usr/bin/env bash
# Session 19 (proposed, c8g.16xlarge, 64 Graviton4 cores, ~10 min with the bootstrap): the stage-1 variant (mode 3) and
# the early low pieces, standalone, B(r,256) on 26 stages and B(r,512) on 51, recurrence leaf; then test.sh once.
#   nohup bash pipe/box/s19.sh > results/s19.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
for i in $(seq 60); do [ -e /usr/include/aarch64-linux-gnu/gmp.h ] && command -v gcc > /dev/null && break; sleep 5; done
R=results/s19-$H.txt; : > $R
(cd pipe && make bin/pipetest_rec bin/pipebench_rec bin/pipetest_stress > ../results/build19.log 2>&1) || { log "s19 build failed"; exit 1; }
for m in 0 3; do for e in 0 1; do
  echo "== pipetest_rec m$m e$e: $(taskset -c 0-55 pipe/bin/pipetest_rec -S 26 -c 16 -K 256 -m $m -e $e -k 0 -n 2000 2>&1 | tail -1)" >> $R
  echo "== pipetest_rec K512 m$m e$e: $(taskset -c 0-55 pipe/bin/pipetest_rec -S 51 -c 16 -K 512 -m $m -e $e -k 0 -n 600 2>&1 | tail -1)" >> $R
done; done
echo "== pipetest_stress m3 e1: $(pipe/bin/pipetest_stress -S 26 -c 16 -K 256 -m 3 -e 1 -k 0 -n 300 2>&1 | tail -1)" >> $R
log "s19 tests: $(grep -c ' 0 failures' $R) of 9 at 0 failures"
for K in 256 512; do S=$([ $K = 256 ] && echo 26 || echo 51); L=$(seq -s, 0 $((S - 1)))
  for m in 0 3; do for e in 0 1; do
    echo "== pipebench_rec K=$K S=$S mode $m early $e" >> $R
    pipe/bin/pipebench_rec -S $S -c 16 -K $K -m $m -e $e -k 0 -secs 6 -cpus $L 2>&1 | grep -E "pipebench S|stage 0:|stage busy|wall" >> $R
  done; done; done
log "s19 pipebench: $(grep -o '[0-9.]* us/block' $R | tr '\n' ' ')"
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
(cd engine-pipe && make -j32 bin/hydra bin/hydra_ref > ../results/build19e.log 2>&1 && PIPE="-PK 512 -PC 16 -TF 1 8 -PM 3 -PE 1" ./test.sh 2>/dev/null | tail -1) > results/s19test-$H.txt 2>&1
log "s19 engine test.sh -PM 3 -PE 1: $(cat results/s19test-$H.txt)"
log "SESSION DONE"
