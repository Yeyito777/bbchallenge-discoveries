#!/usr/bin/env bash
# Session 5: cycles per MAC of the column-slice kernel on Graviton4 (decides whether the stages compute the
# pipeline depth's product). Box side, from ~/w.
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
(cd pipe && make -j16 bin/pipebench > ../results/build-pipe.log 2>&1) || { log "build failed"; exit 1; }
log built
( cd pipe; lscpu | grep -E "Model name|MHz"
  for i in 1 2 3; do PIPE_SLICEBENCH=1 ./bin/pipebench -S 4 -c 16 -K 32 -r 100 -cpu 0 | grep -E "slices|stage product"; done ) > results/s5slice-$H.txt 2>&1
log "SESSION DONE"
