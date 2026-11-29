#!/usr/bin/env bash
# Forced out-of-core vs in-RAM engine at large sizes: full output bytes, sha256. results/<type>-eq.txt
#   eq_test.sh "E RAMK [extra args]" ...      drives /mnt/d*
cd ~/engine && mkdir -p results
exec 9>/tmp/hydra-disk-test.lock; flock -n 9 || { echo "another disk test is running"; exit 1; }
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' '); out=results/$T-eq.txt
DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//'); O=/mnt/d0/eq.out
for spec in "$@"; do
  set -- $spec; E=$1; M=$2; shift 2
  echo "== $(date -u +%H:%M:%S) E=$E in RAM" >> $out
  bin/hydra $E -t $(nproc) -v -o $O 2>&1 | grep -E "^N=|checked" >> $out; a=$(sha256sum < $O | cut -c1-64); echo "  sha $a" >> $out
  for d in ${DA//,/ }; do rm -f $d/[a-z]*[0-9r]; done
  echo "== $(date -u +%H:%M:%S) E=$E disk depths for K > $M limbs $*" >> $out
  bin/hydra $E -t $(nproc) -M $M -D $DA -C -G results/$T-eq-E$E.log -v "$@" -o $O 2>&1 | grep -E "^N=|disk depths|checked|FAIL" >> $out; b=$(sha256sum < $O | cut -c1-64); echo "  sha $b" >> $out
  [ "$a" = "$b" ] && echo "  MATCH" >> $out || echo "  DIFFER" >> $out
  rm -f $O
done
echo DONE >> $out
