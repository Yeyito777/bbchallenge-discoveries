#!/usr/bin/env bash
# Session 9 (run box, i8ge.48xlarge, 16 drives): the store-file pool (OOC_POOL_GB) and sums at the disk depths
# (-DSUM) measured end to end, then three products at once. From ~/engine (integration), after bench/devbox.sh.
# (1) 2^38 from disk as session 7 (b): -b 1 -Z 3 pipeline -M 2^28 -C -O 24; control, then -DSUM + pool; output, certificate,
#     main thread's disk-depth time, drive bytes (diskstats), wall, processor, peak RSS
# (2) three 2^32 x 2^32 products at once (cached transform, 24 threads each, two products per process: the second
#     reuses pooled store files): base, pool, pool + one queue per drive
set -uo pipefail
cd "$(dirname "$0")/.."
NC=$(nproc); DR=$(ls -d /mnt/d* | sort -V); OUT=results/s9-$(hostname).txt; L=results/s9-logs; mkdir -p results $L
DEVS=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print $1}')
PF="-PK 512 -PC 16 -TF 1 8 -PI 1000"
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
dstat() { for d in $DEVS; do awk -v d=$d '$3 == d {print $6, $10}' /proc/diskstats; done | awk '{r += $1; w += $2} END {printf "%.0f %.0f\n", r * 512, w * 512}'; }
DD=""; for d in $DR; do DD="$DD,$d/s9"; done; DD=${DD#,}
one() {   # one LABEL ENV ARGS...
  local lab=$1 env=$2; shift 2
  for d in $DR; do rm -rf $d/s9; mkdir -p $d/s9; done
  local s0=$(dstat)
  env $env /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/hydra 38 -t $NC "$@" -v -o /tmp/s9.out > $L/$lab.log 2>&1; local rc=$?
  local s1=$(dstat) tm=$(grep "^TIME" $L/$lab.log) w u s
  w=$(echo "$tm" | awk '{print $3}'); u=$(echo "$tm" | awk '{print $5}'); s=$(echo "$tm" | awk '{print $7}')
  local rb=$(echo "$s0 $s1" | awk '{printf "%.1f", ($3 - $1) / 1e9}') wb=$(echo "$s0 $s1" | awk '{printf "%.1f", ($4 - $2) / 1e9}')
  log "$lab [$env]: rc=$rc ${tm#TIME } | $(echo "$w * 1000000000 / 2^38" | bc -l | cut -c1-5) ns/step | $(echo "($u + $s) / $w" | bc -l | cut -c1-6) cores | drives read $rb GB written $wb GB | $(grep -ao 'certificate: [A-Z]*' $L/$lab.log | tail -1) | $(grep -a '^N=' $L/$lab.log | tail -1 | cut -c1-40) | sha $(sha256sum < /tmp/s9.out | cut -c1-12)"
  grep -a "main thread in the disk recursion\|^disk depths\|^disk products: fewest\|^sums:\|^disk adds" $L/$lab.log | sed 's/^/    /' | cut -c1-600 | tee -a $OUT
  for d in $DR; do rm -rf $d/s9; done
}
log "session 9 on $NC cores, $(echo $DR | wc -w) drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
log "(1) 2^38 from disk, session 7 (b) options: control, then -DSUM + pool"
one ctl "" -b 1 -Z 3 $PF -M 268435456 -D $DD -C -O 24
one sumpool "OOC_POOL_GB=4000" -b 1 -Z 3 $PF -M 268435456 -D $DD -C -O 24 -DSUM
log "(2) three 2^32 x 2^32 products at once, 24 threads each, cached transform, two products per process"
A=4294967296
D=""; for d in $DR; do D="$D -d $d/s9"; done
three() {   # three LABEL ENV
  local lab=$1 env=$2
  for d in $DR; do rm -rf $d/s9; mkdir -p $d/s9; done
  local s0=$(dstat) t0=$(date +%s.%N)
  for i in 1 2 3; do env $env OOCB_FAST=1 /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/oocbench $A $A -bhat 2 -t 24 $D -direct -nocheck > $L/$lab-$i.log 2>&1 & done; wait
  local s1=$(dstat) t1=$(date +%s.%N)
  local tot=$(echo "$s0 $s1 $t0 $t1" | awk '{printf "%.1f GB/s over %.0f s (read %.0f GB, written %.0f GB)", ($3 - $1 + $4 - $2) / 1e9 / ($6 - $5), $6 - $5, ($3 - $1) / 1e9, ($4 - $2) / 1e9}')
  log "$lab [$env]: drives $tot"
  for i in 1 2 3; do log "    $i: $(grep -o '\[product [0-9]: [^]]*\]' $L/$lab-$i.log | tr '\n' ' ') $(grep -o 'pool [^)]*)' $L/$lab-$i.log) last $(grep -o 'product cpu [0-9.]* core-s (sys [0-9.]*)' $L/$lab-$i.log), $(grep -o '[0-9.]* GB/s' $L/$lab-$i.log | tail -1) | $(grep TIME $L/$lab-$i.log)"; done
  for d in $DR; do rm -rf $d/s9; done
}
three base ""
three pool "OOC_POOL_GB=2000"
three poolioq "OOC_POOL_GB=2000 OOC_IOQ=16 OOC_IOTH=64"
log done
