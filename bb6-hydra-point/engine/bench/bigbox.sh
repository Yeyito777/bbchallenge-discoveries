#!/usr/bin/env bash
# DISK lane on the run box (i8ge.48xlarge, 16 drives): does the asynchronous multiply scale to 16 drives?
#   bash bench/bigbox.sh            from the disk engine's directory (default ~/disk-engine), after bootstrap-hydra.sh
# About 15 minutes. One product shape, 2^33 x 2^33 limbs (137 GB output), cached 3^K transform, -mem 1; THP always.
# Runs: 48 and 192 threads; three products at once at 48 threads each; the old code (1c03431, ~/disk-engine-base) at
# 192 threads for the same shape. Output: results/bigbox-<host>.txt, one line per run (wall, product time, s/GB,
# disk bytes per output byte, GB/s, product processor time, RSS, pass times). Drives already mounted at /mnt/d* are
# used as they are (formatted only when blank, labels hyd<i>, as bench/devbox.sh does); nothing else on the box is
# touched, except that each run deletes its own files on the drives.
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
ln -sfn ~/deps deps; make -s bin/oocbench 2>&1 | grep -E " error"
B0=${BASE:-$HOME/disk-engine-base}; [ -x $B0/bin/oocbench ] || (cd $B0 && ln -sfn ~/deps deps && make -s bin/oocbench 2>&1 | grep -E " error")
DR=$(ls -d /mnt/d* | sort -V); ND=$(echo $DR | wc -w); DARGS=""; for d in $DR; do DARGS="$DARGS -d $d"; mkdir -p $d/disk; done
DDARGS=""; for d in $DR; do DDARGS="$DDARGS -d $d/disk"; done        # our files only, in disk/ on each drive
AN=8589934592; BN=8589934592; P=2305843009213693951; NC=$(nproc)
mkdir -p results; OUT=results/bigbox-$(hostname).txt
export OOCB_FAST=1
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
clean() { for d in $DR; do rm -rf $d/disk/*; done; }
line() {   # line LABEL OUTFILE: one result line from an oocbench output with /usr/bin/time
  local o=$2 z=$(( (AN + BN) * 8 ))
  local t=$(grep -o "time=[0-9.]*" $o | tail -1 | cut -d= -f2) io=$(grep -o "io=[0-9.]* GB" $o | tail -1 | awk -F'[= ]' '{print $2}')
  local pc=$(grep -o "product cpu [0-9.]*" $o | awk '{print $3}') ph=$(grep -o "(p1 [^)]*)" $o | tail -1)
  local tm=$(grep "^TIME" $o) ok=$(grep -o "residues [a-zA-Z]*" $o)
  local pg=$( [ -n "$pc" ] && echo "$pc / ($z/1000000000)" | bc -l || echo 0)
  printf "%-36s product %7.1f s  %5.3f s/GB  %5.2f B/B  %5.1f GB/s  product cpu %s core-s = %5.2f core-s per GB of output  wall/user/sys/RSS_KB %s  %s %s\n" "$1" "$t" \
    "$(echo "$t / ($z/1000000000)" | bc -l)" "$(echo "$io*1000000000 / $z" | bc -l)" "$(echo "$io / $t" | bc -l)" "${pc:--}" "$pg" "${tm#TIME }" "$ph" "$ok" | tee -a $OUT
}
run() { local lab=$1 bin=$2; shift 2; clean; /usr/bin/time -f "TIME %e %U %S %M" $bin "$@" > /tmp/bb.out 2>&1; line "$lab" /tmp/bb.out; }
S="$AN $BN $DDARGS -direct -nocheck -bhat 1 -mem 1 -prime $P"
log "DISK bigbox: $NC cores, $ND drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
run "async t=48" bin/oocbench $S -t 48
run "async t=192" bin/oocbench $S -t $NC
log "three products at once, 48 threads each"
clean; t0=$(date +%s.%N)
for k in 1 2 3; do /usr/bin/time -f "TIME %e %U %S %M" bin/oocbench $S -t 48 > /tmp/bb$k.out 2>&1 & done; wait
t1=$(date +%s.%N); for k in 1 2 3; do line "  x3 #$k t=48" /tmp/bb$k.out; done
log "  x3 together: $(echo "$t1 - $t0" | bc) s wall including fill and transform builds"
run "old code (1c03431) t=192" $B0/bin/oocbench $S -t $NC
clean; log done
