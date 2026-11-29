#!/usr/bin/env bash
# Session 22 (proposed, c8g.16xlarge, ~7 min with the bootstrap): the generated assembly leaf on Graviton4, alone
# (dependent chain, against leafbench's best C leaf v_rec2) and in the pipeline (B(r,256) on 26 stages, B(r,512) on 51,
# mode 0), with pipetest at both sizes for each asm variant.
#   nohup bash pipe/box/s22.sh > results/s22.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
for i in $(seq 60); do [ -e /usr/include/aarch64-linux-gnu/gmp.h ] && command -v gcc > /dev/null && break; sleep 5; done
R=results/s22-$H.txt; : > $R
(cd pipe && make bin/leafasm_test bin/leafbench_t13 bin/pipetest_asm bin/pipetest_asmi bin/pipebench_asm bin/pipebench_asmi bin/pipebench_rec > ../results/build22.log 2>&1) || { log "s22 build failed"; tail -5 results/build22.log >> $PG; exit 1; }
for v in asm asmi; do
  echo "== pipetest_$v 26: $(taskset -c 0-55 pipe/bin/pipetest_$v -S 26 -c 16 -K 256 -m 0 -k 0 -n 1500 2>&1 | tail -1)" >> $R
  echo "== pipetest_$v 51: $(taskset -c 0-55 pipe/bin/pipetest_$v -S 51 -c 16 -K 512 -m 0 -k 0 -n 500 2>&1 | tail -1)" >> $R
done
log "s22 tests: $(grep -c ' 0 failures' $R) of 4 at 0 failures"
for r in 1 2; do echo "== leafasm_test run $r" >> $R; taskset -c 2 pipe/bin/leafasm_test 2 20000 >> $R 2>&1; done
echo "== leafbench_t13" >> $R; taskset -c 2 pipe/bin/leafbench_t13 1.5 2>&1 | grep -E "base|rec|same" >> $R
log "s22 leaf: $(grep -o 'dependent [0-9.]* us/block' $R | tr '\n' ' ')"
for K in 512 256; do S=$([ $K = 256 ] && echo 26 || echo 51); L=$(seq -s, 0 $((S - 1)))
  for b in pipebench_rec pipebench_asm pipebench_asmi; do
    echo "== $b K=$K S=$S" >> $R
    pipe/bin/$b -S $S -c 16 -K $K -m 0 -k 0 -secs 5 -cpus $L 2>&1 | grep -E "pipebench S|stage 0:|stage busy" >> $R
  done; done
log "s22 pipebench: $(grep -o '[0-9.]* us/block;' $R | tr '\n' ' ')"
log "SESSION DONE"
