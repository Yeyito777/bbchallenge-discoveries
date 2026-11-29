#!/usr/bin/env bash
# Run box session for the certificate phase: (1) pre-flight of the run's new largest product shape (-multest, random
# operands, 192 threads); (2) chain speed in RAM with and without checker threads; (3) forced-disk rehearsal with the
# certificate, uninterrupted and killed/resumed.
#   bench/certbox.sh PARTS [E]      PARTS: any of 1 2 3 (e.g. "23"); E: log2 steps for parts 2-3 (default 36)
P=${1:-123}; E=${2:-36}; MK=$((1 << (E - 10)))
cd ~/engine; mkdir -p results; out=results/certbox-$(hostname -s).txt; : > $out
D=$(ls -d /mnt/d* | sort -V | paste -sd,); clean() { for d in ${D//,/ }; do sudo rm -rf $d/* $d/.snap; done; }
log() { echo "== $(date -u +%T) $*" >> $out; }
if [[ $P == *1* ]]; then clean; log "1. multest 76212567702 x 710866916950"
bin/hydra -t 192 -O 192 -D $D -multest 76212567702 710866916950 2>&1 | grep -E "MULTEST|PRETEST|INTEG|maxrss" >> $out; clean; fi
[[ $P == *2* ]] || [[ $P == *3* ]] || { echo DONE >> $out; exit 0; }
log "2. chain 2^$E in RAM, without / with -Z 3, twice"
for r in 1 2; do for z in "" "-Z 3"; do echo -n "[$z] " >> $out; bin/hydra $E -t $(nproc) $z -v -o ~/o36 2>&1 | grep -E "^N=|certificate" | tr '\n' ' ' >> $out; echo >> $out; done; done
head -c 8 ~/o36 > ~/ref1
log "3. forced disk 2^$E, RAMK 2^$((E - 10)), -b 1 -Z 3: uninterrupted"
H="bin/hydra $E -t $(nproc) -D $D -M $MK -b 1 -Z 3 -C"
$H -v -G ~/c1.log -o ~/c1 2>&1 | grep -E "^N=|certificate|INTEG|disk depths" | cut -c1-200 >> $out; cmp -s ~/ref1 ~/c1 && echo "  low limb = RAM run" >> $out || echo "  LOW LIMB DIFFERS" >> $out
clean; log "3b. killed at ~50%, resumed"
T=$(awk '/^N=/{for(i=1;i<=NF;i++) if ($i ~ /^time=/) {sub("time=","",$i); print $i}}' $out | tail -1)
$H -G ~/c2.log -o ~/c2 > /dev/null 2>&1 & P=$!; sleep $(echo "$T * 0.5" | bc); kill -9 $P; wait $P 2>/dev/null
echo "  killed after $(grep -c ' ckpt ' ~/c2.log) checkpoints" >> $out
$H -r -v -G ~/c2.log -o ~/c2 2>&1 | grep -E "^N=|certificate:|INTEG" | cut -c1-200 >> $out; cmp -s ~/ref1 ~/c2 && echo "  low limb = RAM run" >> $out || echo "  LOW LIMB DIFFERS" >> $out
clean; echo DONE >> $out
