#!/usr/bin/env bash
# Session 6 (dev box, >= 48 cores, drives at /mnt/d*): where disk mode's extra time goes, and the merge/certificate/size
# question for the in-RAM rate. From ~/engine (integration); branch pipe built in ~/engine-pipe.
#   bash bench/s6.sh        output: results/s6-<host>.txt (summary lines) and results/s6-logs/ (every run's -v output)
set -uo pipefail
cd "$(dirname "$0")/.."
NC=$(nproc); DR=$(ls -d /mnt/d* | sort -V); DD=""; for d in $DR; do DD="$DD,$d/s6"; done; DD=${DD#,}
OUT=results/s6-$(hostname).txt; L=results/s6-logs; mkdir -p results $L
PK="-PK 256 -PC 16"
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
one() {   # one LABEL BIN E ENV ARGS...: 2^E steps
  local lab=$1 bin=$2 e=$3 env=$4; shift 4
  for d in $DR; do rm -rf $d/s6; mkdir -p $d/s6; done
  env $env /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" $bin $e -t $NC "$@" -v -o /tmp/s6.out > $L/$lab.log 2>&1; local rc=$?
  local tm=$(grep "^TIME" $L/$lab.log) w u s
  w=$(echo "$tm" | awk '{print $3}'); u=$(echo "$tm" | awk '{print $5}'); s=$(echo "$tm" | awk '{print $7}')
  log "$lab: rc=$rc ${tm#TIME } | $(echo "$w * 1000000000 / 2^$e" | bc -l | cut -c1-5) ns/step | $(echo "($u + $s) / $w" | bc -l | cut -c1-5) cores | $(grep -ao 'certificate: [A-Z]*' $L/$lab.log | tail -1) | $(grep -a '^N=' $L/$lab.log | tail -1 | cut -c1-60) | sha $(sha256sum < /tmp/s6.out | cut -c1-12)"
  grep -a "^pipeline: [0-9]* stages\|^main thread: \|main thread in the disk recursion\|^disk depths" $L/$lab.log | sed 's/^/    /' | tee -a $OUT
  for d in $DR; do rm -rf $d/s6; done
}
log "session 6 on $NC cores, $(echo $DR | wc -w) drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
log "(1) in RAM, 2^34, -b 1 $PK: branch pipe as PIPE left it, integration without and with the certificate"
one ram34-pipe ~/engine-pipe/bin/hydra 34 "" -b 1 $PK
one ram34-int bin/hydra 34 "" -b 1 $PK
one ram34-int-Z3 bin/hydra 34 "" -b 1 -Z 3 $PK
log "(2) 2^34 -b 1 -Z 3 $PK: RAM against forced disk (-M 2^24: 4 disk depths, -C), old and kept subtree buffers, 24 threads per product"
one disk34 bin/hydra 34 "" -b 1 -Z 3 $PK -M 16777216 -D $DD -C
one disk34-fresh bin/hydra 34 "DSUB_FRESH=1" -b 1 -Z 3 $PK -M 16777216 -D $DD -C
one disk34-O24 bin/hydra 34 "" -b 1 -Z 3 $PK -M 16777216 -D $DD -C -O 24
log "(3) 2^36, the same (-M 2^26: 4 disk depths)"
one ram36-int-Z3 bin/hydra 36 "" -b 1 -Z 3 $PK
one disk36 bin/hydra 36 "" -b 1 -Z 3 $PK -M 67108864 -D $DD -C
one disk36-fresh bin/hydra 36 "DSUB_FRESH=1" -b 1 -Z 3 $PK -M 67108864 -D $DD -C
one disk36-O24 bin/hydra 36 "" -b 1 -Z 3 $PK -M 67108864 -D $DD -C -O 24
log "(4) test_cert.sh with the pipeline (the disk-product fault before a kill, OOC_FAULT=2)"
first=$(echo $DR | awk '{print $1}')
PIPE="$PK" DISKDIR=$first ./test_cert.sh > $L/test_cert-pipe.log 2>&1; echo "test_cert exit $?" >> $L/test_cert-pipe.log
grep -E "^[0-9]\. |MISSED|BAD|not tested|caught after|exit" $L/test_cert-pipe.log | tee -a $OUT
log done
