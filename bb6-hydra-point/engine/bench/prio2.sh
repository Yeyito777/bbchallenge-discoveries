#!/usr/bin/env bash
cd ~/engine && mkdir -p results
out=results/i8ge.48xlarge-prio2.txt; : > $out
log() { echo "== $(date -u +%H:%M:%S) $*" >> $out; }
DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//'); clean() { for d in ${DA//,/ }; do find $d -maxdepth 1 -type f -delete; done; }
log "2^38 in RAM"; bin/hydra 38 -t 192 -v -o /mnt/d0/o38r 2>&1 | grep -E "^N=" >> $out
log "2^38 disk RAMK 2^28"; bin/hydra 38 -t 192 -M 268435456 -D $DA -v -o /mnt/d0/o38d 2>&1 | grep -E "^N=|disk adds|disk depths" | sed "s/phases.*thread-s/thread-s/" | cut -c1-230 >> $out
cmp -s /mnt/d0/o38r /mnt/d0/o38d && echo "  2^38 MATCH" >> $out || echo "  2^38 DIFFER" >> $out; rm -f /mnt/d0/o38r /mnt/d0/o38d; clean
log "2^40 disk RAMK 2^29 (was 2952 s, adds 463 s)"; bin/hydra 40 -t 192 -M 536870912 -D $DA -v -o /mnt/d0/o40 2>&1 | grep -E "^N=|disk adds|disk depths" | sed "s/phases.*thread-s/thread-s/" | cut -c1-230 >> $out
sha256sum < /mnt/d0/o40 | cut -c1-16 >> $out; echo "  (earlier runs: fd433b6f4370b632)" >> $out; rm -f /mnt/d0/o40; clean
echo DONE >> $out
