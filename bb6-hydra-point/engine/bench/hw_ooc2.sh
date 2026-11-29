#!/usr/bin/env bash
cd ~/engine && make -s all >/dev/null 2>&1
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' '); out=results/$T-ooc2.txt; : > $out
NP=$(nproc); DA=""; for d in /mnt/d*; do DA="$DA -d $d"; done
log() { echo "== $*" >> $out; }
log "check files 2^27 x 2^27 + 1"; bin/oocbench 134217728 134217729 -t $NP -l2 17 -M 512 -G 8 $DA -direct >> $out 2>&1
for sz in "1073741824 1073741824 -l2 19" "4294967296 4294967296 -l2 20" "4294967296 6807355392 -l2 20" "8589934592 8589934592 -l2 21"; do
  log "ooc $sz"; bin/oocbench ${sz} -t $NP -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1; done
log "2^32 M 1024"; bin/oocbench 4294967296 4294967296 -l2 20 -t $NP -M 1024 -G 16 $DA -direct -nocheck >> $out 2>&1
log "2^32 threads x2"; bin/oocbench 4294967296 4294967296 -l2 20 -t $((NP*2)) -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1
echo DONE >> $out
