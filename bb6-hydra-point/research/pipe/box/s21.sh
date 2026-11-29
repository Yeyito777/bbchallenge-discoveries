#!/usr/bin/env bash
# Session 21 (run box i8ge.48xlarge, 192 Graviton4 cores, THP always, <= ~25 min of box with the bootstrap; after DISK
# and SUMS): the chain-rate / cores table for DISK's model. Engine engine-pipe d3d9e28 (new leaf), 2^36 per
# configuration (2^34 once, for the fixed cost per run), -v profile (per-depth waits and product latency per K,
# processor by thread kind, pinned threads, cpus free of spinners). Runs in priority order; a run is skipped when it
# would end after the time limit.
#   nohup bash pipe/box/s21.sh > results/s21.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
START=$(date +%s); LIMIT=${LIMIT:-1080}            # seconds of runs after the build (~18 min)
(cd engine-pipe && make -j64 bin/hydra bin/hydra_ref > ../results/build21.log 2>&1) || { log "s21 build failed"; tail -5 results/build21.log >> $PG; exit 1; }
B5="-PK 512 -PC 16 -TF 1 8 -PI 1000"
C1="$B5"
C2="$B5 -UW 1 -TK 4096 4 -PG 41 2 47 4 -w 4"
C3="$B5 -UW 1 -TK 1024 4 -PG 41 2 47 4 -w 4"
C4="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -PG 21 2 23 3 -w 4"
C5="-w 4"
for P in "$C2" "$C4"; do echo "== test.sh PIPE=$P: $(cd engine-pipe && PIPE="$P" ./test.sh 2>/dev/null | tail -1)" >> results/s21test-$H.txt; done
log "s21 test.sh: $(grep -c ' 0 failures' results/s21test-$H.txt) of 2 at 0 failures"
[ "$(grep -c ' 0 failures' results/s21test-$H.txt)" = 2 ] || { log "s21 test.sh failed, stopping"; exit 1; }
R=results/s21-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Socket|NUMA node"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; } > $R
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
run() { local tag=$1 est=$2 cpus=$3 E=$4; shift 4
  if [ $(( $(date +%s) - START + est )) -gt $LIMIT ]; then log "skipped $tag (time)"; return; fi
  local ts=""; [ "$cpus" != 192 ] && ts="taskset -c 0-$((cpus - 1))"
  echo "== $tag: cpus $cpus, E=$E, $*" >> $R
  $ts engine-pipe/bin/hydra $E -t $cpus -v "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s21 $tag: $(t_of "$tag")"; }
run "C1 E34" 40 192 34 $C1
run "C1" 100 192 36 $C1
run "C2" 105 192 36 $C2
run "C4" 110 192 36 $C4
run "C5" 175 192 36 $C5
run "C3" 105 192 36 $C3
run "C2 cpus 128" 120 128 36 $C2
run "C4 cpus 128" 120 128 36 $C4
run "C2 cpus 96" 140 96 36 $C2
run "C4 cpus 96" 140 96 36 $C4
log "SESSION DONE"
