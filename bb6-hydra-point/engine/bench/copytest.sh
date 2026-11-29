#!/usr/bin/env bash
# Off-box copy at scale: (A) a forced-disk run alone; (B) the same run with ckpt_store push to S3 alongside, pinned
# to the CPUs hydra leaves free; (C) the run killed at ~60%, push left to store the last checkpoint, every drive
# wiped, pull, resume. All three outputs must be identical.
#   bench/copytest.sh URLS.json E RAMK WORKERS
cd ~/engine; U=$1 E=$2 M=$3 W=$4; out=results/copytest-$(hostname -s).txt; : > $out
D=$(ls -d /mnt/d* | sort -V | paste -sd,); clean() { for d in ${D//,/ }; do sudo rm -rf $d/* $d/.snap; done; }
log() { echo "== $(date -u +%H:%M:%S) $*" | tee -a $out; }
H="bin/hydra $E -t $(nproc) -M $M -D $D -C"
clean; log "A: alone"; /usr/bin/time -f "A wall %e s" $H -G ~/A.log -o ~/oA 2>&1 | grep -E "^N=|wall" >> $out
TA=$(awk '/wall/{print $3}' $out)
clean; log "B: with push ($W workers)"
( /usr/bin/time -f "B wall %e s" $H -G ~/B.log -o ~/oB 2>&1 | grep -E "^N=|wall" >> $out ) & sleep 2
taskset -c "$(bench/freecpus.sh)" python3 -I bench/ckpt_store.py push urls:$U runB $D --every 0 --workers $W > ~/pushB.log 2>&1 & P=$!
wait %1; kill $P; wait $P 2>/dev/null
grep -c stored ~/pushB.log | sed 's/^/B push rounds /' >> $out; grep -v stored ~/pushB.log | sort | uniq -c | head -5 >> $out
clean; log "C: kill at 60%, push, wipe, pull, resume"
$H -G ~/C.log -o ~/oC > /dev/null 2>&1 & HP=$!; sleep 2
taskset -c "$(bench/freecpus.sh)" python3 -I bench/ckpt_store.py push urls:$U runC $D --every 0 --workers $W > ~/pushC.log 2>&1 & P=$!
sleep $(echo "$TA * 0.6" | bc); kill -9 $HP; wait $HP 2>/dev/null; log "C: engine killed"
want=$(awk '$1=="CHAIN"{print $2}' /mnt/d0/manifest)
for i in $(seq 600); do grep -q "CHAIN $want" ~/pushC.log && break; sleep 1; done; sleep 1; kill $P; wait $P 2>/dev/null
grep -c stored ~/pushC.log | sed 's/^/C push rounds /' >> $out; tail -1 ~/pushC.log >> $out
clean; log "C: drives wiped"; python3 -I bench/ckpt_store.py pull urls:$U runC $D --workers $W >> $out 2>&1
log "C: resume"; /usr/bin/time -f "C resume wall %e s" $H -r -G ~/C.log -o ~/oC 2>&1 | grep -E "^N=|wall|INTEG" >> $out
grep -E "resume" ~/C.log >> $out
for f in oA oB oC; do echo "$f $(sha256sum < ~/$f | cut -c1-16)" >> $out; done
cmp -s ~/oA ~/oB && cmp -s ~/oA ~/oC && echo "ALL THREE IDENTICAL" >> $out || echo "DIFFER" >> $out
clean; echo DONE >> $out
