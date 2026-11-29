#!/usr/bin/env bash
# Session 7 (run box, i8ge.48xlarge): where disk mode's extra time at 2^38 goes. From ~/engine (integration).
# (a) 2^38 forced disk, default; (b) the same with -O 24; (c) with DSUB_FRESH=1 (skipped if behind schedule);
# (d) 2^36 and 2^38 in RAM without -Z; (e) test_cert.sh with the pipeline.
# Evidence per run: IPI counts from /proc/interrupts (summed over cpus) and /proc/vmstat deltas before/after; the -v
# lines (main's context switches, the stage threads' split, the leaf, the disk recursion by kind); in (a) a 30 s
# perf record -g of the main thread and of one stage thread in the middle of the run.
set -uo pipefail
cd "$(dirname "$0")/.."
NC=$(nproc); DR=$(ls -d /mnt/d* | sort -V); DD=""; for d in $DR; do DD="$DD,$d/s7"; done; DD=${DD#,}
OUT=results/s7-$(hostname).txt; L=results/s7-logs; mkdir -p results $L; START=$(date +%s)
PF="-PK 512 -PC 16 -TF 1 8 -PI 1000"
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
ipis() { awk '/^ *IPI|^ *[A-Z][A-Z][A-Z]:/{s=0; for(i=2;i<=NF;i++) if($i ~ /^[0-9]+$/) s+=$i; n=$1; $1=""; print n, s, $0}' /proc/interrupts | awk '{print $1, $2}'; }
vmst() { grep -E "^(pgfault|pgmajfault|thp_fault_alloc|thp_fault_fallback|thp_split_page|thp_collapse_alloc|numa_hint_faults|nr_tlb_remote_flush|nr_tlb_local_flush_all|pgmigrate_success|compact_stall) " /proc/vmstat; }
delta() { join <(sort "$1") <(sort "$2") | awk '{d=$3-$2; if (d) printf "%s %d; ", $1, d}'; }
perfgrab() {   # perfgrab PID LABEL: 30 s of the main thread and of one stage thread, in the middle of the run
  local pid=$1 lab=$2; sleep 170
  local stage=$(ps -L -o tid=,pcpu= -p $pid --sort=-pcpu 2>/dev/null | awk -v p=$pid '$1 != p {print $1; exit}')
  perf record -q -g -t $pid -o /tmp/pm.data -- sleep 30 > /dev/null 2>&1 &
  [ -n "$stage" ] && perf record -q -g -t $stage -o /tmp/ps.data -- sleep 30 > /dev/null 2>&1 &
  wait
  perf report -i /tmp/pm.data --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -30 > $L/$lab-perf-main.txt
  [ -n "$stage" ] && perf report -i /tmp/ps.data --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -30 > $L/$lab-perf-stage.txt
  perf report -i /tmp/pm.data --stdio --children --sort sym -g none --percent-limit 2 2>/dev/null | grep -v '^#' | grep '%' | head -30 > $L/$lab-perf-main-children.txt
}
one() {   # one LABEL E ENV PERF ARGS...
  local lab=$1 e=$2 env=$3 pf=$4; shift 4
  for d in $DR; do rm -rf $d/s7; mkdir -p $d/s7; done
  ipis > /tmp/i0; vmst > /tmp/v0
  env $env /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/hydra $e -t $NC "$@" -v -o /tmp/s7.out > $L/$lab.log 2>&1 & local hp=$!
  sleep 1; local pid=$(pgrep -P $hp -f "bin/hydra" | head -1)
  [ "$pf" = 1 ] && [ -n "$pid" ] && perfgrab $pid $lab &
  wait $hp; local rc=$?; wait
  ipis > /tmp/i1; vmst > /tmp/v1
  local tm=$(grep "^TIME" $L/$lab.log) w u s
  w=$(echo "$tm" | awk '{print $3}'); u=$(echo "$tm" | awk '{print $5}'); s=$(echo "$tm" | awk '{print $7}')
  log "$lab: rc=$rc ${tm#TIME } | $(echo "$w * 1000000000 / 2^$e" | bc -l | cut -c1-5) ns/step | $(echo "($u + $s) / $w" | bc -l | cut -c1-6) cores | $(grep -ao 'certificate: [A-Z]*' $L/$lab.log | tail -1) | $(grep -a '^N=' $L/$lab.log | tail -1 | cut -c1-50) | sha $(sha256sum < /tmp/s7.out | cut -c1-12)"
  echo "    IPIs: $(delta /tmp/i0 /tmp/i1)" | tee -a $OUT
  echo "    vmstat: $(delta /tmp/v0 /tmp/v1)" | tee -a $OUT
  grep -a "^pipeline: [0-9]* stages\|^main thread: \|main thread in the disk recursion\|^disk depths\|^disk products: fewest" $L/$lab.log | sed 's/^/    /' | tee -a $OUT
  for d in $DR; do rm -rf $d/s7; done
}
log "session 7 on $NC cores, $(echo $DR | wc -w) drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
log "(a) 2^38 forced disk (-M 2^28, 4 disk depths, -C) -b 1 -Z 3 $PF, default threads per product; perf of main and a stage"
one a-disk38 38 "" 1 -b 1 -Z 3 $PF -M 268435456 -D $DD -C
log "(b) the same with -O 24"
one b-disk38-O24 38 "" 0 -b 1 -Z 3 $PF -M 268435456 -D $DD -C -O 24
if [ $(( $(date +%s) - START )) -lt 1500 ]; then
  log "(c) the same with DSUB_FRESH=1 (the old per-subtree buffers)"
  one c-disk38-fresh 38 "DSUB_FRESH=1" 0 -b 1 -Z 3 $PF -M 268435456 -D $DD -C
else log "(c) skipped: behind schedule"; fi
log "(d) in RAM without -Z: 2^36 and 2^38"
one d-ram36-noZ 36 "" 0 -b 1 $PF
one d-ram38-noZ 38 "" 0 -b 1 $PF
log "(e) test_cert.sh with the pipeline (-PK 256 -PC 16)"
first=$(echo $DR | awk '{print $1}')
PIPE="-PK 256 -PC 16" DISKDIR=$first ./test_cert.sh > $L/test_cert-pipe.log 2>&1; echo "test_cert exit $?" >> $L/test_cert-pipe.log
grep -E "^[0-9]\. |MISSED|BAD|not tested|caught after|exit" $L/test_cert-pipe.log | tee -a $OUT
log done
