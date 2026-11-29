#!/usr/bin/env bash
# Session 23 (c8g.16xlarge, 64 Graviton4 cores, ~10 min with the bootstrap): where the team product's time goes in situ.
# 1. test.sh with flat teams (-TQ 1) on the two chain shapes; 2. teambench (the engine's team product with a main
# thread posting to a spinning worker, phase timers): iso / in / out / both, hub against flat, teams 5-8, adjacent and
# spread cpus, with and without memory-copy load; 3. the engine in situ with -TP 1 (team phase timers, hand-over and
# hand-back): B(r,256) at 2^32 (the K = 256 team binds), and B(r,512) cut to fit 64 cores at 2^31 (the K = 512 team);
# flat teams, and -WS 1 (main <-> spinning worker waits spin only).
#   nohup bash pipe/box/s23.sh > results/s23.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
(cd engine-pipe && make -j64 bin/hydra bin/hydra_ref > ../results/build23.log 2>&1) || { log "s23 engine build failed"; tail -5 results/build23.log >> $PG; exit 1; }
(cd pipe && make bin/teambench >> ../results/build23.log 2>&1) || { log "s23 teambench build failed"; tail -5 results/build23.log >> $PG; exit 1; }
log "s23 built"
B256="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4"
B512="-PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4 -TH 512 -s 2048 -R 0"
T=results/s23test-$H.txt; : > $T
TCONF="-l 1|-T 3 -TL 64 -TH 100000 -L 8|-p 64 -t 4 -w 2|-l 3 -p 1024 -t 4"; TNS="4097 100003 1000000 3333333 16777216 25000001"
for P in "$B256" "$B256 -TQ 1" "$B256 -TF 2 8 -TQ 1" "$B512 -TQ 1"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" CONFIGS="$TCONF" timeout 240 ./test.sh $TNS 2>/dev/null | tail -1)" >> $T; done
NOK=$(grep -c ' 0 failures' $T); log "s23 test.sh: $NOK of 4 at 0 failures"
[ "$(grep -c ' 0 failures' <(head -1 $T))" = 1 ] || { log "s23: the hub path failed test.sh, stopping"; exit 1; }
FLATS="0 1"; [ "$NOK" = 4 ] || { FLATS=0; log "s23: flat teams not bit-exact here, hub only"; }
R=results/s23-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Socket|NUMA node"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; } > $R
seqc() { seq -s, $1 $2; }
tb() { echo "== teambench $*${TB_HOG:+ TB_HOG=$TB_HOG}${TB_SPIN:+ TB_SPIN=$TB_SPIN}${TB_FLOAT:+ TB_FLOAT=$TB_FLOAT}" >> $R; /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" pipe/bin/teambench "$@" >> $R 2>&1; }
for f in $FLATS; do
  for t in 12 10 8 6; do tb 512 812 0 $t 0.5 $(seqc 0 $t) $f; done
  for np in 7 8; do tb 512 812 $np 8 0.5 $(seqc 0 8) $f; done                     # more primes: one per thread in the transforms
  tb 512 512 0 8 0.5 $(seqc 0 8) $f
  for t in 8 5; do tb 256 406 0 $t 0.5 $(seqc 0 $t) $f; done
  tb 256 256 0 8 0.5 $(seqc 0 8) $f
  tb 512 812 0 8 0.5 0,8,16,24,32,40,48,56,4 $f                                   # spread over the mesh
  # interference (team on cpus 0-8): busy neighbours without memory traffic, neighbours copying memory, bursty unpinned
  # copiers kept off the team's cpus, allowed onto them, and more of them than the free cpus (rehearsal 1's picture)
  TB_SPIN=9-63 tb 512 812 0 8 0.5 $(seqc 0 8) $f
  TB_HOG=9-63 tb 512 812 0 8 0.5 $(seqc 0 8) $f
  TB_FLOAT=48:9-63 tb 512 812 0 8 0.5 $(seqc 0 8) $f
  TB_FLOAT=48:0-63 tb 512 812 0 8 0.5 $(seqc 0 8) $f
  TB_FLOAT=96:0-63 tb 512 812 0 8 0.5 $(seqc 0 8) $f
  TB_HOG=9-63 tb 256 406 0 8 0.5 $(seqc 0 8) $f
done
log "s23 teambench: $(grep -c '^both' $R) points, $(grep -c MISMATCH $R) mismatches"
run() { local tag=$1 E=$2; shift 2
  echo "== $tag: E=$E, $*" >> $R
  /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" engine-pipe/bin/hydra $E -t 64 -v "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s23 $tag: $(tail -40 $R | grep -o 'time=[0-9.]*' | tail -1)"; }
run "B256 hub" 32 $B256 -TP 1
for f in $FLATS; do [ $f = 1 ] && run "B256 flat" 32 $B256 -TQ 1 -TP 1; done
run "B256 no timers" 32 $B256
for f in $FLATS; do [ $f = 1 ] && run "B256 flat spin-only" 32 $B256 -TQ 1 -WS 1 -TP 1; done
for f in $FLATS; do [ $f = 1 ] && run "B256 teams 8 flat" 32 $B256 -TF 2 8 -TQ 1 -TP 1; done
run "B512 hub" 31 $B512 -TP 1
for f in $FLATS; do [ $f = 1 ] && run "B512 flat" 31 $B512 -TQ 1 -TP 1; done
for f in $FLATS; do [ $f = 1 ] && run "B512 flat spin-only" 31 $B512 -TQ 1 -WS 1 -TP 1; done
for f in $FLATS; do [ $f = 1 ] && run "B512 flat pools on free cpus" 31 $B512 -TQ 1 -PX -TP 1; done
run "B512 hub pools on free cpus" 31 $B512 -PX -TP 1
log "SESSION DONE"
