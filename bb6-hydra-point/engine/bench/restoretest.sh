#!/usr/bin/env bash
# Off-box copy rates on the run box: a fake checkpoint of NENT entries x 16 drives x 4 GiB (random bytes), pushed
# with 64 workers (as alongside the run), then the drives wiped and pulled back with each worker count given.
#   bench/restoretest.sh URLS.json NENT W1 [W2 ...]
cd ~/engine; mkdir -p results; U=$1 NE=$2; shift 2; out=results/restore-$(hostname -s).txt; : > $out
D=$(ls -d /mnt/d* | sort -V | paste -sd,); clean() { for d in ${D//,/ }; do sudo rm -rf $d/* $d/.snap; done; }
clean; mk() { for d in ${D//,/ }; do for e in $(seq $NE); do head -c 4294967296 /dev/urandom > $d/f$e & done; done; wait; }
t0=$(date +%s.%N); mk; echo "made $NE x $(echo ${D//,/ } | wc -w) x 4 GiB in $(echo "$(date +%s.%N) - $t0" | bc) s" >> $out
{ printf 'hydra-manifest 1\n'; for e in $(seq $NE); do echo "E A$e f$e 536870912 536870913 0 0"; done; printf 'CHAIN 0000000000000001 1\nEND\n'; } > /mnt/d0/manifest
python3 -I bench/ckpt_store.py push urls:$U pf ${D} --workers 64 --pool 1200 >> $out 2>&1
for w in "$@"; do
  clean; sync; echo 3 | sudo tee /proc/sys/vm/drop_caches > /dev/null
  python3 -I bench/ckpt_store.py pull urls:$U pf ${D} --workers $w | sed "s/^/pull $w workers: /" >> $out 2>&1
done
clean; echo DONE >> $out
