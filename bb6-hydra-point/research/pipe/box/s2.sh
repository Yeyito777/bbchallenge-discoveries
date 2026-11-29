#!/usr/bin/env bash
# Session 2 (lead, 2026-11-12): latency of the first product above the pipeline. Box side, from ~/w, 48-core Graviton4.
#   nohup bash pipe/box/s2.sh > results/s2.log 2>&1 &
# 1. prodbench: q x 3^(64K) for K = 256, 512, 1024 at q = K and 1.585 K limbs, CRT profiles size-optimal / >= 5..8
#    primes, teams of 1-12 pinned next to the caller; latency and processor time per product.
# 2. the engine at 2^32 with the pipeline off: default; 8-prime transforms for K <= 8192; teams of 8 at the two
#    smallest team depths (helpers never nap); both. In-situ product time per depth from -v.
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
log "start, $NC cores"
(cd pipe && make bin/prodbench > ../results/build-prodbench.log 2>&1) || { log "prodbench build failed"; exit 1; }
(cd engine-pipe && make -j16 bin/hydra > ../results/build-engine-pipe.log 2>&1) || { log "engine build failed"; exit 1; }
log built
pipe/bin/prodbench 0.2 12 256 512 1024 > results/prodbench-$H.txt 2>&1
log "prodbench done"
R=results/engprod-$H.txt
for P in "" "-PN 8 8192" "-TF 2 8 -R 0" "-PN 8 8192 -TF 2 8 -R 0"; do
  echo "== E=32 off $P"; engine-pipe/bin/hydra 32 -t $NC -v $P 2>&1 | grep -vE "^ *$"
done > $R 2>&1
log "engine runs done"
log "SESSION DONE"
