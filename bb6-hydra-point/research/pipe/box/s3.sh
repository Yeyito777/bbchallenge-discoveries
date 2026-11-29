#!/usr/bin/env bash
# Session 3: the one confirmation run on the run box type (i8ge.48xlarge, 192 Graviton4 cores), only with the lead's OK.
# Box side, from ~/w:   nohup bash pipe/box/s3.sh > results/s3.log 2>&1 &
# Builds; test.sh once with the production pipeline configuration; then the baseline at 2^34, B(r,512) at 2^34 and
# 2^36, B(r,256) at 2^34, B(r,512) with serial adds up to 2^17 limbs (-A 131072) at 2^34. Every run prints wall, processor time, the pipeline's accounting and the per-depth profile.
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
log "start, $NC cores"
for e in engine-base engine-pipe; do (cd $e && make -j64 bin/hydra bin/hydra_ref > ../results/build-$e.log 2>&1) || { log "$e build failed"; exit 1; }; done
log built
P512="-PK 512 -PC 16 -TF 1 8 -PI 1000"
P256="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000"
(cd engine-pipe && PIPE="$P512" ./test.sh 2>/dev/null | tail -1) > results/s3test-$H.txt 2>&1
log "test.sh with $P512: $(cat results/s3test-$H.txt)"
R=results/s3time-$H.txt
run() { local tag=$1; shift; echo "== $tag: $*"; "$@" 2>&1 | grep -vE "^ *$"; }
{
  lscpu | grep -E "Model name|^CPU\(s\)|NUMA node|L3"
  run "E=34 base" engine-base/bin/hydra 34 -t $NC -v
  run "E=34 B(r,512)" engine-pipe/bin/hydra 34 -t $NC -v $P512
  run "E=34 B(r,256)" engine-pipe/bin/hydra 34 -t $NC -v $P256
  run "E=34 B(r,512) -A 131072" engine-pipe/bin/hydra 34 -t $NC -v $P512 -A 131072
  run "E=36 B(r,512)" engine-pipe/bin/hydra 36 -t $NC -v $P512
} > $R 2>&1
log "runs done: $(grep -o 'time=[0-9.]*' $R | tr '\n' ' ')"
log "SESSION DONE"
