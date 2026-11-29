#!/usr/bin/env bash
# Extra i8ge.48xlarge runs: engine 2^38; out-of-core with half the threads; engine and out-of-core at once.
cd ~/engine
out=results/i8ge.48xlarge-extra.txt; : > $out
log() { echo "== $(date -u +%H:%M:%S) $*" >> $out; }
DA=""; for d in /mnt/d*; do DA="$DA -d $d"; done
log "ooc 2^32 -t 96"; bin/oocbench 4294967296 4294967296 -l2 20 -t 96 -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1
log "overlap: hydra 2^36 alone was 141.1 s; ooc 2^33 -t 96 alone measured next"
bin/oocbench 8589934592 8589934592 -l2 21 -t 96 -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1
log "overlap: both at once"
( bin/hydra 36 -t 192 -v 2>&1 | grep -E "cpus|main thread|^N=" | sed 's/^/  hydra: /' >> $out ) &
sleep 2; bin/oocbench 8589934592 8589934592 -l2 21 -t 96 -M 512 -G 16 $DA -direct -nocheck 2>&1 | sed 's/^/  ooc: /' >> $out
wait
log "hydra E=38"; bin/hydra 38 -t 192 -v 2>&1 | grep -E "cpus|main thread|^N=" >> $out
echo DONE >> $out
