#!/usr/bin/env bash
# Integration branch, one end-to-end figure on the run box (i8ge.48xlarge, 192 cores, 16 drives), about 15 minutes:
# H^(2^38)(10) with the pipeline bottom (B(r,512), c 16, a never-napping team of 8 at K 512), the certificate (-Z 3),
# truncated (-b 1), forced onto disk as the old rehearsal was (-M 2^28: 4 disk depths, checkpoints -C), with the
# asynchronous disk multiply; then the same in RAM. Old engine on this box: 670 s from disk (full output, no -b, no
# certificate), 574 s in RAM.
#   bash bench/int38.sh          from the integration engine's directory (default ~/int-engine), after bootstrap-hydra.sh
#                                (needs ~/breakthrough/cert/cert.[ch], as the engine's Makefile expects)
# Output: results/int38-<host>.txt: each run's -v profile (per depth), wall, user+sys processor time, peak RSS, disk
# bytes moved, the result line; the two results must agree. Drives already mounted at /mnt/d* are used as they are
# (formatted only when blank, labels hyd<i>); this script writes only in int/ on each drive and removes it after.
set -uo pipefail
cd "$(dirname "$0")/.."
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled >/dev/null
devs=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print "/dev/"$1}')
used=" $(for d in $devs; do sudo blkid -o value -s LABEL $d; done | tr '\n' ' ') "
i=0; for d in $devs; do
  L=$(sudo blkid -o value -s LABEL $d)
  if [[ $L != hyd* ]]; then while [[ $used == *" hyd$i "* ]]; do i=$((i+1)); done; L=hyd$i; used="$used$L "; sudo mkfs.xfs -f -q -L $L $d; fi
  m=/mnt/d${L#hyd}; mountpoint -q $m || { sudo mkdir -p $m && sudo mount -o noatime $d $m && sudo chown $USER $m; }
done
ln -sfn ~/deps deps; make -s bin/hydra 2>&1 | grep -E " error"
DR=$(ls -d /mnt/d* | sort -V); DD=""; for d in $DR; do mkdir -p $d/int; rm -rf $d/int/*; DD="$DD,$d/int"; done; DD=${DD#,}
NC=$(nproc); mkdir -p results; OUT=results/int38-$(hostname).txt; O=/tmp/int38
PIPEF="-PK 512 -PC 16 -TF 1 8 -PI 1000"
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
one() {   # one LABEL ARGS...: full -v output into the results, then a summary line
  local lab=$1; shift
  log "== $lab: bin/hydra 38 -t $NC $*"
  local base=$(df -B1 --output=used $DR | awk 'NR>1{s+=$1} END{print s}')
  ( pk=0; while :; do u=$(df -B1 --output=used $DR | awk 'NR>1{s+=$1} END{print s}'); [ $u -gt $pk ] && { pk=$u; echo $pk > /tmp/int38.dpk; }; sleep 1; done ) & local pp=$!
  /usr/bin/time -f "TIME wall %e s user %U s sys %S s maxrss %M KB" bin/hydra 38 -t $NC "$@" -v -o $O.$lab > /tmp/int38.log 2>&1; local rc=$?
  kill $pp 2>/dev/null; wait $pp 2>/dev/null
  local dpk=$(( $(cat /tmp/int38.dpk 2>/dev/null || echo $base) - base )); rm -f /tmp/int38.dpk
  cat /tmp/int38.log >> $OUT
  local tm=$(grep "^TIME" /tmp/int38.log) res=$(grep -a "^N=" /tmp/int38.log | tail -1) mv=$(grep -ao "[0-9.]* GB moved" /tmp/int38.log | tail -1)
  local cert=$(grep -ao "certificate: [A-Z]*" /tmp/int38.log | tail -1)
  local w=$(echo "$tm" | awk '{print $3}') u=$(echo "$tm" | awk '{print $6}') s=$(echo "$tm" | awk '{print $9}')
  log "SUMMARY $lab rc=$rc ${tm#TIME } | $(echo "$w * 1000000000 / 274877906944" | bc -l | cut -c1-5) ns/step | processor $(echo "($u + $s) / $w" | bc -l | cut -c1-6) cores on average | peak disk $(echo "$dpk / 1000000000" | bc -l | cut -c1-7) GB | ${mv:-no disk} | $cert | $res"
}
log "integration 2^38 on $NC cores, $(echo $DR | wc -w) drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
one disk -b 1 -Z 3 $PIPEF -M 268435456 -D $DD -C -G /tmp/int38.ckpt
for d in $DR; do rm -rf $d/int; done
one ram -b 1 -Z 3 $PIPEF
if cmp -s $O.disk $O.ram; then log "disk and RAM results identical ($(sha256sum < $O.ram | cut -c1-16))"; else log "RESULTS DIFFER between disk and RAM"; fi
rm -f $O.disk $O.ram; log done
