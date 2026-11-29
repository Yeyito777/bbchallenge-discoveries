#!/usr/bin/env bash
# Session 24 (c8g.16xlarge, ~8 min with the bootstrap): the range CRT (-TC 1, engine-pipe 221272c) on Graviton4.
# 1. crttest (every team product against flint_mpn_mul, teams 2-12) and test.sh with -TC 1; 2. teambench with
# TB_CRT=1 at K = 256 / 512 / 1024, teams 4-12, hub and flat (s23 has the same points without it); 3. the engine with
# -TC 1 -TP 1: B(r,256) at 2^32 and the 64-core cut of B(r,512) at 2^31 (s23's runs with -TC 1 added).
#   nohup bash pipe/box/s24.sh > results/s24.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
(cd engine-pipe && make -j64 bin/hydra bin/hydra_ref > ../results/build24.log 2>&1) || { log "s24 engine build failed"; tail -5 results/build24.log >> $PG; exit 1; }
(cd pipe && make bin/teambench bin/crttest >> ../results/build24.log 2>&1) || { log "s24 bench build failed"; tail -5 results/build24.log >> $PG; exit 1; }
log "s24 built"
T=results/s24test-$H.txt; : > $T
pipe/bin/crttest 12 60 256 512 1024 >> $T 2>&1; CT=$?
log "s24 crttest: $(tail -1 $T)"
B256="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4"
B512="-PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4 -TH 512 -s 2048 -R 0"
TCONF="-l 1|-T 3 -TL 64 -TH 100000 -L 8|-p 64 -t 4 -w 2|-l 3 -p 1024 -t 4"; TNS="4097 100003 1000000 3333333 16777216 25000001"
for P in "$B256 -TC 1" "$B256 -TF 2 8 -TQ 1 -TC 1" "$B512 -TQ 1 -TC 1"; do
  echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" CONFIGS="$TCONF" timeout 240 ./test.sh $TNS 2>/dev/null | tail -1)" >> $T; done
NOK=$(grep -c ' 0 failures' $T); log "s24 test.sh: $NOK of 3 at 0 failures"
[ "$NOK" = 3 ] && [ $CT = 0 ] || { log "s24: range CRT not bit-exact here, stopping"; exit 1; }
R=results/s24-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)"; } > $R
seqc() { seq -s, $1 $2; }
tb() { echo "== teambench $* TB_CRT=1" >> $R; TB_CRT=1 /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" pipe/bin/teambench "$@" >> $R 2>&1; }
for f in 1 0; do
  for t in 12 10 8 6; do tb 512 812 0 $t 0.5 $(seqc 0 $t) $f; done
  tb 512 812 7 8 0.5 $(seqc 0 8) $f
  tb 512 512 0 8 0.5 $(seqc 0 8) $f
  for t in 8 6 5; do tb 256 406 0 $t 0.5 $(seqc 0 $t) $f; done
  for t in 8 6 4; do tb 1024 1624 0 $t 0.5 $(seqc 0 $t) $f; done
done
log "s24 teambench: $(grep -c '^both' $R) points, $(grep -c MISMATCH $R) mismatches"
run() { local tag=$1 E=$2; shift 2
  echo "== $tag: E=$E, $*" >> $R
  /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" engine-pipe/bin/hydra $E -t 64 -v "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s24 $tag: $(tail -40 $R | grep -o 'time=[0-9.]*' | tail -1)"; }
run "B256 flat range CRT" 32 $B256 -TQ 1 -TC 1 -TP 1
run "B256 flat range CRT no timers" 32 $B256 -TQ 1 -TC 1
run "B256 hub range CRT" 32 $B256 -TC 1 -TP 1
run "B256 teams 8 flat range CRT" 32 $B256 -TF 2 8 -TQ 1 -TC 1 -TP 1
run "B512 flat range CRT" 31 $B512 -TQ 1 -TC 1 -TP 1
run "B512 flat range CRT pools on free cpus" 31 $B512 -TQ 1 -TC 1 -PX -TP 1
run "B512 hub range CRT" 31 $B512 -TC 1 -TP 1
log "SESSION DONE"
