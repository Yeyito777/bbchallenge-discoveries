#!/usr/bin/env bash
# Session 8, extra (after s8.sh): where the kernel time of a product from disk goes, and the two drive switches.
# Same product as s8 (1): 2^30 x 2^30 limbs, cached transform, 12 threads, 2 drives, O_DIRECT.
set -uo pipefail
cd "$(dirname "$0")/.."
DR=$(ls -d /mnt/d* | sort -V); OUT=results/s8-$(hostname).txt; L=results/s8-logs; mkdir -p $L
D=""; for d in $DR; do mkdir -p $d/s8; D="$D -d $d/s8"; done
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
A=1073741824
x() {   # x LABEL ENV ARGS: one run, its products' lines (with -bhat 2 the second product reuses pooled store files)
  local lab=$1 env=$2; shift 2
  for d in $DR; do rm -rf $d/s8/*; done
  env $env OOCB_FAST=1 /usr/bin/time -f "TIME wall %e user %U sys %S" bin/oocbench "$@" -nocheck > $L/$lab.log 2>&1
  log "$lab [$env]: $(grep -o '\[product [0-9]: [^]]*\]' $L/$lab.log | tr '\n' ' ') $(grep -o 'pool [^)]*)' $L/$lab.log) last product $(grep -o 'product cpu [0-9.]* core-s (sys [0-9.]*)' $L/$lab.log) | $(grep TIME $L/$lab.log)"
}
log "(4) kernel time of a product from disk: the drive switches and the I/O pool size (12 threads)"
x base2 "" $A $A -bhat 2 -t 12 $D -direct
x pool "OOC_POOL_GB=400" $A $A -bhat 2 -t 12 $D -direct
x ioq "OOC_IOQ=2" $A $A -bhat 2 -t 12 $D -direct
x ioth16 "OOC_IOTH=16" $A $A -bhat 2 -t 12 $D -direct
x both "OOC_POOL_GB=400 OOC_IOQ=2" $A $A -bhat 2 -t 12 $D -direct
# a kernel profile of the timed (second) product, base and pool, system-wide on this otherwise idle box
for v in "" "OOC_POOL_GB=400"; do
  for d in $DR; do rm -rf $d/s8/*; done
  rm -f /tmp/s8.fifo; mkfifo /tmp/s8.fifo; lab=kperf${v:+-pool}
  env $v OOCB_FAST=1 OOCB_PERFCTL=/tmp/s8.fifo sudo -E perf record -q -a -F 199 --control=fifo:/tmp/s8.fifo -D -1 -o /tmp/s8k.perf -- bin/oocbench $A $A -bhat 2 -t 12 $D -direct -nocheck > $L/$lab.log 2>&1
  sudo perf report -i /tmp/s8k.perf --stdio --no-children --sort sym 2>/dev/null | grep -v '^#' | grep '%' | head -40 > $L/$lab-perf.txt
  log "$lab: top kernel/user symbols: $(head -8 $L/$lab-perf.txt | awk '{printf "%s %s; ", $1, $NF}')"
done
for d in $DR; do rm -rf $d/s8; done
log "extra done"
