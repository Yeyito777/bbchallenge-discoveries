#!/usr/bin/env bash
# Session 8 (dev box: i8ge.6xlarge Graviton4 or i7ie.6xlarge Emerald Rapids; 24 vCPU, 192 GB, 2 drives at /mnt/d*):
# processor time of the out-of-core multiply at 12 and 24 threads and where it goes; FLINT against the in-RAM
# four-step for a top-RAM-depth product (memory and processor time); the in-RAM peak with and without RAM products
# of different depths computing at once. From ~/engine (integration):  bash bench/s8.sh
# Output: results/s8-<host>.txt (summary) and results/s8-logs/ (perf reports, RSS timelines, -v logs).
set -uo pipefail
cd "$(dirname "$0")/.."
NC=${NC:-$(nproc)}; DR=${DR:-$(ls -d /mnt/d* | sort -V)}; OUT=results/s8-$(hostname).txt; L=results/s8-logs; mkdir -p results $L
D=""; for d in $DR; do mkdir -p $d/s8; D="$D -d $d/s8"; done
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
gcc -O3 -march=native -Ideps/flint/include -o bin/flintmem bench/flintmem.c -Ldeps/flint/lib -Wl,-rpath,$PWD/deps/flint/lib -lflint -lgmp -lpthread
ob() {   # ob LABEL PERF ARGS...: one oocbench run (fast fill, no check), its summary line; PERF=1: flat profile of the timed product
  local lab=$1 pf=$2; shift 2
  for d in $DR; do rm -rf $d/s8/*; done
  if [ "$pf" = 1 ] && [ -z "${NOPERF:-}" ]; then
    rm -f /tmp/s8.fifo; mkfifo /tmp/s8.fifo
    OOCB_FAST=1 OOCB_PERFCTL=/tmp/s8.fifo /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" perf record -q -F 499 --control=fifo:/tmp/s8.fifo -D -1 -o /tmp/s8.perf -- bin/oocbench "$@" -nocheck > $L/$lab.log 2>&1
    perf report -i /tmp/s8.perf --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -60 > $L/$lab-perf.txt
    perf report -i /tmp/s8.perf --stdio --no-children --sort dso 2>/dev/null | grep -v '^#' | grep '%' | head -12 > $L/$lab-perf-dso.txt
  else OOCB_FAST=1 /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/oocbench "$@" -nocheck > $L/$lab.log 2>&1; fi
  log "$lab: $(grep -o 'bhat build [0-9.]* s' $L/$lab.log) $(grep -o 'product cpu.*' $L/$lab.log | cut -c1-240) | $(grep TIME $L/$lab.log)"
}
log "session 8 on $NC cpus, $(echo $DR | wc -w) drives, $(lscpu | grep -m1 'Model name' | sed 's/ *Model name: *//'), THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"
A=${A:-1073741824}
log "(1) out-of-core multiply, 2^30 x 2^30 limbs with the cached transform (-bhat 1), from disk (-direct, 2 drives) and all in RAM"
for t in ${TS:-12 24}; do ob disk-t$t 0 $A $A -bhat 1 -t $t $D -direct; ob ram-t$t 0 $A $A -bhat 1 -t $t; done
ob disk-t24-perf 1 $A $A -bhat 1 -t 24 $D -direct
ob ram-t24-perf 1 $A $A -bhat 1 -t 24
ob ram-t12-perf 1 $A $A -bhat 1 -t 12
log "(2) a top-RAM-depth product (q = P = 0.79 K): FLINT against the four-step in RAM (no cached transform)"
for s in ${S2:-212000000 424000000}; do for t in 8 24; do
  bin/flintmem $s $s $t | tee -a $OUT
  ob ram-plain-$s-t$t 0 $s $s -t $t
done; done
log "(3) in-RAM peak: 2^35 forced disk (-M 2^25, -m 256 so the top RAM depths have no cached transform), no pipeline, with and without RAM products of >= 10M limbs one at a time"
for e in "" ${MS:-10000000}; do
  DD=""; for d in $DR; do rm -rf $d/s8; mkdir -p $d/s8; DD="$DD,$d/s8"; done; DD=${DD#,}
  ( while :; do awk -v t=$(date +%s.%N) '/VmRSS/{print t, $2}' /proc/$(pgrep -n -x hydra 2>/dev/null || echo 1)/status 2>/dev/null; sleep 0.25; done ) > $L/rss-ser$e.txt & sp=$!
  HYDRA_MULSER=$e /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/hydra ${E3:-35} -t $NC -b 1 -Z 3 -M ${M3:-33554432} -D $DD -C -m 256 -v -o /tmp/s8.out > $L/hydra35-ser$e.log 2>&1
  kill $sp; log "hydra 35 MULSER=${e:-off}: $(grep TIME $L/hydra35-ser$e.log) | $(grep -ao 'certificate: [A-Z]*' $L/hydra35-ser$e.log | tail -1) | sha $(sha256sum < /tmp/s8.out | cut -c1-12) | peak RSS sampled $(sort -k2,2n $L/rss-ser$e.txt | tail -1 | awk '{print $2/1e6}') GB"
done
for d in $DR; do rm -rf $d/s8; done
log done
