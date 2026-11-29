#!/usr/bin/env bash
# Session 16: the leaf's suspects on Graviton4 (c8g.8xlarge), leafbench (c = 16): every variant 2 s twice, then
# perf stat per variant (cycles, instructions, branch misses, backend stalls) on its dependent chain.
#   nohup bash pipe/box/s16.sh > results/s16.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
for i in $(seq 60); do command -v gcc > /dev/null && [ -e /usr/include/gmp.h ] && break; sleep 5; done
for i in $(seq 24); do perf --version > /dev/null 2>&1 && break; sleep 5; done
(cd pipe && make bin/leafbench > ../results/build16.log 2>&1) || { log "s16 build failed"; exit 1; }
R=results/s16-$H.txt; { lscpu | grep -E "Model name|^CPU\(s\)"; gcc --version | head -1; } > $R
for r in 1 2; do echo "== leafbench run $r" >> $R; taskset -c 2 pipe/bin/leafbench 2 >> $R 2>&1; done
log "s16 leafbench: $(grep -o 'dependent [0-9.]*' $R | tr '\n' ' ')"
for v in 0 1 2 3 4 5 6 7; do
  echo "== perf variant $v" >> $R
  taskset -c 2 perf stat -x, -e cycles,instructions,branch-misses,stalled-cycles-backend,stalled-cycles-frontend pipe/bin/leafbench 1 $v >> $R 2>&1 || echo "perf failed" >> $R
done
log "SESSION DONE"
