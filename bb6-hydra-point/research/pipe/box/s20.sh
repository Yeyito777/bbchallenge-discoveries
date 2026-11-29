#!/usr/bin/env bash
# Session 20 (proposed, c8g.16xlarge, ~8 min with the bootstrap): message cost, standalone, recurrence leaf, mode 0:
# prefetch modes (-pf 1/2), one flag line per message (-msg 1), time-triggered first poll (-msg 2), both (-msg 3);
# B(r,256) on 26 stages and B(r,512) on 51. Main's wait and the stages' busy share for each.
#   nohup bash pipe/box/s20.sh > results/s20.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
for i in $(seq 60); do [ -e /usr/include/aarch64-linux-gnu/gmp.h ] && command -v gcc > /dev/null && break; sleep 5; done
R=results/s20-$H.txt; : > $R
(cd pipe && make bin/pipetest_rec bin/pipebench_rec bin/pipetest_stress > ../results/build20.log 2>&1) || { log "s20 build failed"; exit 1; }
for m in 1 2 3; do echo "== pipetest_rec msg $m: $(taskset -c 0-55 pipe/bin/pipetest_rec -S 51 -c 16 -K 512 -m 0 -k 0 -msg $m -n 300 2>&1 | tail -1)" >> $R; done
echo "== pipetest_stress msg 3: $(pipe/bin/pipetest_stress -S 26 -c 16 -K 256 -m 0 -k 0 -msg 3 -n 150 2>&1 | tail -1)" >> $R
log "s20 tests: $(grep -c ' 0 failures' $R) of 4 at 0 failures"
for K in 512 256; do S=$([ $K = 256 ] && echo 26 || echo 51); L=$(seq -s, 0 $((S - 1)))
  for cf in "0 0" "0 2" "1 0" "2 0" "1 2" "3 0" "0 1"; do set -- $cf; [ $K = 256 ] && [ "$cf" = "0 1" ] && continue
    echo "== pipebench_rec K=$K S=$S msg $1 pf $2" >> $R
    pipe/bin/pipebench_rec -S $S -c 16 -K $K -m 0 -k 0 -msg $1 -pf $2 -secs 5 -cpus $L 2>&1 | grep -E "pipebench S|stage 0:|stage busy" >> $R
  done; done
log "s20 pipebench: $(grep -o '[0-9.]* us/block;' $R | tr '\n' ' ')"
log "SESSION DONE"
