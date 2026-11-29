#!/usr/bin/env bash
# I/O priority session (i8ge.48xlarge): add alone, 2^38 disk with/without priority, 2^40 disk with priority
cd ~/engine && mkdir -p results
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' '); out=results/$T-prio.txt; : > $out
log() { echo "== $(date -u +%H:%M:%S) $*" >> $out; }
NP=$(nproc); DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//')
clean() { for d in ${DA//,/ }; do find $d -maxdepth 1 -type f -delete; done; }
log "addbench 2^33 limbs (64 GB each)"; bin/hydra -D $DA -addbench 8589934592 >> $out 2>&1; clean
for I in 1 0; do log "2^38 disk RAMK 2^28 -I $I"; bin/hydra 38 -t $NP -M 268435456 -D $DA -I $I -v -o /mnt/d0/o38 2>&1 | grep -E "^N=|disk adds|disk depths" | cut -c1-200 >> $out
  sha256sum < /mnt/d0/o38 | cut -c1-16 >> $out; clean; done
log "2^40 disk RAMK 2^29 -I 1 (was 2952 s, adds 463 s)"; bin/hydra 40 -t $NP -M 536870912 -D $DA -I 1 -v -o /mnt/d0/o40 2>&1 | grep -E "^N=|disk adds|disk depths" | cut -c1-200 >> $out
sha256sum < /mnt/d0/o40 | cut -c1-16 >> $out; clean
echo DONE >> $out
