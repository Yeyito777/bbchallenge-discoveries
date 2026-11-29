#!/usr/bin/env bash
# Session 6 (rerun with scratch on /dev/shm): the rebase onto engine main (certificate) and M3's first build.
# Box side, from ~/w; 48-core Graviton4. Results in results/s6*.txt; one line per step in results/progress.txt.
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j16 bin/hydra bin/hydra_ref > ../results/build-engine-pipe.log 2>&1) || { log "build failed"; tail -5 results/build-engine-pipe.log >> $PG; exit 1; }
(cd pipe && mkdir -p bin && gcc -O2 -std=gnu11 -I../engine-pipe/fftp -o bin/m3addtest m3addtest.c -lgmp -lpthread) || { log "m3addtest build failed"; exit 1; }
log built
T=results/s6test-$H.txt; : > $T
for P in "" "-PK 256 -PC 16" "-Z 2" "-PK 256 -PC 16 -Z 2" "-PK 512 -PC 32 -Z 2" "-M3 1" "-M3 2" "-M3 3" "-PK 256 -PC 16 -M3 3" "-PK 256 -PC 16 -M3 3 -Z 2"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> $T
done
log "test.sh: $(grep -c ' 0 failures' $T) of 10 at 0 failures"
mkdir -p epwrap/bin; printf '#!/bin/sh\nexec %s/engine-pipe/bin/hydra "$@" -PK 256 -PC 16 -M3 3\n' "$HOME/w" > epwrap/bin/hydra; chmod +x epwrap/bin/hydra; ln -sf ~/w/engine-pipe/bin/hydra_ref epwrap/bin/hydra_ref
C=results/s6cert-$H.txt; : > $C
echo "== test_engine.sh, plain build" >> $C; bash breakthrough/cert/test_engine.sh engine-pipe /dev/shm/ce1 >> $C 2>&1; log "test_engine plain: $(grep -E '^[123]\.' $C | tr '\n' ' ')"
echo "== test_engine.sh, with -PK 256 -PC 16 -M3 3" >> $C; bash breakthrough/cert/test_engine.sh epwrap /dev/shm/ce2 >> $C 2>&1; log "test_engine pipeline+M3: $(grep -E '^[123]\.' $C | tail -3 | tr '\n' ' ')"
echo "== PIPE_FAULT (must fail with exit 3)" >> $C
for N in 3333333 16777216; do for F in 1 100 5000; do
  o=$(PIPE_FAULT=$F engine-pipe/bin/hydra -n $N -t 6 -PK 256 -PC 16 -M3 3 -Q 1 -Z 3 -o /dev/shm/pf.out 2>&1); rc=$?
  echo "N=$N PIPE_FAULT=$F rc=$rc $(grep -a 'certificate:' <<< "$o" | cut -c1-40)" >> $C
done; done
log "PIPE_FAULT: $(grep -c 'rc=3 certificate: FAILED' $C) of 6 caught"
(cd engine-pipe && DISKDIR=/dev/shm PIPE="-PK 256 -PC 16 -M3 3" ./test_disk.sh 2>/dev/null | tail -1) > results/s6disk-$H.txt 2>&1
log "test_disk with pipeline+M3: $(cat results/s6disk-$H.txt)"
M=results/s6m3add-$H.txt
pipe/bin/m3addtest 3000 12 > $M 2>&1
for mut in nowait early; do
  sed -e "$( [ $mut = nowait ] && echo 's/    if (prev) pend_wait(prev, pseq, hi + 8);/    (void)prev;/' || echo 's/    atomic_store_explicit(\&me->prog, hi, memory_order_release);/    atomic_store_explicit(\&me->prog, hi + M3BLK, memory_order_release);/' )" engine-pipe/fftp/m3add.h > /dev/shm/m3add.h
  cp pipe/m3addtest.c /dev/shm/ && (cd /dev/shm && gcc -O2 -std=gnu11 -I. -o m3mut m3addtest.c -lgmp -lpthread) && { echo "mutant $mut: $(/dev/shm/m3mut 300 8 2>/dev/null | tail -1)" >> $M; }
done
log "m3addtest: $(head -1 $M); $(grep mutant $M | tr '\n' ' ')"
log "SESSION DONE"
